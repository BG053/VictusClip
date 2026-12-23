// Captura -> RTX (NVENC) -> buffer de replay / gravacao.
// Em notebook hibrido a tela pertence a GPU Intel. Um calculo curto nela converte a imagem para NV12 direto em memoria que a
// CPU le, sem copias no caminho; so' esses 3 MB por quadro vao para a RTX, que codifica no circuito dedicado.
// Para nao pesar no jogo: um despertar por quadro, nada no motor 3D da RTX e nada no cache de disco do Windows.
#include "engine.h"
#include "grab.h"
#include "mp4.h"
#include <d3d11.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mftransform.h>
#include <mferror.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <deque>
#include <memory>
#include <math.h>
#include "../third_party/nvEncodeAPI.h"
#include "nv12.h"

bool g_syncTest = false;
namespace {
const int RATE = 48000;
const int AAC_DELAY = 0;                                    // medido com --sync: o codificador AAC do Windows sai alinhado

static void yieldGpu(ID3D11Device* d) { Com<IDXGIDevice> x; if (d && SUCCEEDED(d->QueryInterface(__uuidof(IDXGIDevice), x.vput()))) x->SetGPUThreadPriority(-7); }   // o jogo sempre primeiro

// ---------- replay em disco ----------
// So' o bloco de 1 MB em montagem fica na RAM. Tudo protegido por Engine::rm, menos a escrita em si.
struct Ring {
    struct B { uint8_t* p; uint64_t id; };
    HANDLE f = INVALID_HANDLE_VALUE; std::wstring path; uint64_t blocks = 0, head = 0; B cur{}; std::deque<B> full; uint8_t* spare = nullptr;
    bool open(uint64_t cap) {
        path = appDataDir() + fmtw(L"\\replay-%lu.tmp", GetCurrentProcessId()); head = 0;
        f = CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NOT_CONTENT_INDEXED | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_NO_BUFFERING, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        blocks = (cap + BLK - 1) / BLK; FILE_ALLOCATION_INFO a; a.AllocationSize.QuadPart = blocks * BLK; if (!SetFileInformationByHandle(f, FileAllocationInfo, &a, sizeof a)) { close(); return false; }   // reserva o espaco ja'
        lowIo(f); return true;
    }
    void close() {
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f); f = INVALID_HANDLE_VALUE; blocks = head = 0;
        for (auto& b : full) VirtualFree(b.p, 0, MEM_RELEASE); full.clear(); if (cur.p) VirtualFree(cur.p, 0, MEM_RELEASE); if (spare) VirtualFree(spare, 0, MEM_RELEASE); cur.p = spare = nullptr;
    }
    bool put(const uint8_t* d, uint32_t n, bool& wake) {
        if (full.size() > 64) return false;                  // disco parado ha' muitos segundos
        while (n) {
            if (!cur.p) { cur = {spare ? spare : ioPages(), head / BLK}; spare = nullptr; if (!cur.p) return false; }
            uint32_t at = head % BLK, k = std::min(n, BLK - at); memcpy(cur.p + at, d, k); head += k; d += k; n -= k;
            if (!(head % BLK)) { full.push_back(cur); cur.p = nullptr; wake = true; }
        }
        return true;
    }
    void give(uint8_t* p) { if (spare) VirtualFree(p, 0, MEM_RELEASE); else spare = p; }
    bool write(const B& b) const { return ioAt(f, true, b.p, BLK, b.id % blocks * BLK); }
    bool gone(uint64_t id) const { return head / BLK > id + blocks; }   // ja' sobrescrito
    uint64_t low() const { uint64_t h = head / BLK; return h >= blocks ? (h - blocks + 1) * BLK : 0; }
};
struct Pkt { int64_t pts; uint64_t off; uint32_t size : 31, key : 1; };

struct Recorder {                                            // grava em thread propria: disco lento nao trava a captura
    struct Item { std::vector<uint8_t> d; int64_t pts; bool key, video; };
    Mp4Writer mp4; std::deque<Item> q; std::mutex m; std::condition_variable cv; std::thread th;
    std::wstring path; std::atomic<bool> closing{false}; std::atomic<int64_t> base{-1}; int64_t stopAt = INT64_MAX;
    size_t qBytes = 0; bool overflow = false, wantKey = false;
    void push(const uint8_t* d, size_t n, int64_t pts, bool key, bool video) {
        if (video) { if (base < 0) { if (!key) return; base = pts; }
            if (wantKey && !key) return; wantKey = false; }
        if (base < 0 || pts < base - 106666 || pts > stopAt) return;
        { std::lock_guard<std::mutex> l(m);
          if (qBytes > (256u << 20)) { overflow = true; if (video) wantKey = true; return; }
          q.push_back({std::vector<uint8_t>(d, d + n), pts - base, key, video}); qBytes += n; }
        cv.notify_one();
    }
    void run() {
        background(L"gravacao");
        for (;;) {
            Item it;
            { std::unique_lock<std::mutex> l(m); cv.wait(l, [&] { return closing || !q.empty(); });
              if (q.empty()) break; it = std::move(q.front()); q.pop_front(); qBytes -= it.d.size(); }
            if (it.video) mp4.video(it.d.data(), it.d.size(), it.pts, it.key); else mp4.audio(it.d.data(), it.d.size());
        }
    }
};

std::mutex shotM; EngineShot shot;
struct Cursor { bool visible = false; int x = 0, y = 0, w = 0, h = 0; std::vector<uint32_t> px; std::vector<uint8_t> inv; };

struct Engine {
    static const int64_t KEEP = 5000000, GOP = 20000000;     // tela parada: 2 quadros por segundo bastam; quadro-chave a cada 2 s
    Config cfg; EngineEvents ev;
    std::atomic<bool> quit{false}, up{false}, forceKey{false}, wantShot{false}, sys{true}, mic{false}; std::atomic<float> sysGain{1}, micGain{1};
    std::thread tVid, tDisk, tAud; std::vector<std::thread> jobs; std::mutex jobsM;
    int64_t t0 = 0; int W = 0, H = 0; UINT P = 0;            // P = bytes por linha da imagem convertida
    // Intel (ou a GPU dona da tela)
    Com<IDXGIOutput1> out; Com<ID3D11Device> dev; Com<ID3D11DeviceContext> ctx; ScreenGrab cap; Com<IDXGIOutputDuplication> dup; bool oldWay = false; int capMiss = 0, told = -1; int64_t lastImg = 0, newAt = 0, pause = 0;   // cap: captura nova; dup: a antiga, para quando a nova nao serve
    Com<ID3D11Buffer> nv12, rd; Com<ID3D11UnorderedAccessView> uv; Com<ID3D11Texture2D> copy; bool have = false; int srcW = 0, srcH = 0, misses = 0; int64_t retryAt = 0; HRESULT lastErr = 0;
    // RTX
    Com<ID3D11Device> ndev; HMODULE nvdll = nullptr; NV_ENCODE_API_FUNCTION_LIST nv{}; void* enc = nullptr;
    NV_ENC_INPUT_PTR in = nullptr; NV_ENC_OUTPUT_PTR bs = nullptr; std::vector<uint8_t> sps, pps, au; bool sent = false; int64_t sentPts = 0, lastPts = -KEEP, lastKey = -GOP; uint32_t idx = 0;
    // buffer
    std::mutex rm; std::condition_variable dcv; bool diskQuit = false, skip = false; Ring ring; std::deque<Pkt> vq, aq; std::shared_ptr<Recorder> rec; int64_t recStart = 0;
    std::atomic<uint64_t> frames{0}, late{0}; uint64_t wakes = 0; std::atomic<int64_t> audioPts{0}; HANDLE evQuit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Engine() { CloseHandle(evQuit); }

    static double cpu() { FILETIME a, b, k, u; GetThreadTimes(GetCurrentThread(), &a, &b, &k, &u); return ((((uint64_t)k.dwHighDateTime + u.dwHighDateTime) << 32) + k.dwLowDateTime + (uint64_t)u.dwLowDateTime) / 1e7; }
    void fail(const std::wstring& s) { logf("falha: %ls", s.c_str()); if (ev.failed) ev.failed(s); }

    // ---------------- inicializacao ----------------
    bool findOutput(Com<IDXGIAdapter1>& ad) {
        Com<IDXGIFactory1> f; CreateDXGIFactory1(__uuidof(IDXGIFactory1), f.vput());
        int k = 0; Com<IDXGIAdapter1> a, firstA; Com<IDXGIOutput> o, firstO;
        for (int i = 0; f->EnumAdapters1(i, a.put()) == S_OK; i++)
            for (int j = 0; a->EnumOutputs(j, o.put()) == S_OK; j++) {
                if (!firstO) { firstO = o; firstA = a; }
                if (k++ == cfg.monitor) { ad = a; return SUCCEEDED(o->QueryInterface(__uuidof(IDXGIOutput1), out.vput())); }
            }
        if (!firstO) return false;
        ad = firstA; return SUCCEEDED(firstO->QueryInterface(__uuidof(IDXGIOutput1), out.vput()));
    }
    bool initCapture() {
        Com<IDXGIAdapter1> ad; if (!findOutput(ad)) return false;
        HRESULT r = D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS, nullptr, 0, D3D11_SDK_VERSION, dev.put(), nullptr, ctx.put());
        if (FAILED(r)) { logf("device da tela: %08lx", r); return false; }
        // Em GPU integrada a CPU le o proprio buffer onde o calculo escreve. Nas demais, passa por uma copia.
        D3D11_FEATURE_DATA_D3D11_OPTIONS1 o1{}; dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS1, &o1, sizeof o1);
        D3D11_BUFFER_DESC b{}; b.ByteWidth = P * H * 3 / 2; b.BindFlags = D3D11_BIND_UNORDERED_ACCESS; b.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS; b.CPUAccessFlags = o1.MapOnDefaultBuffers ? D3D11_CPU_ACCESS_READ : 0;
        if (FAILED(r = dev->CreateBuffer(&b, nullptr, nv12.put()))) { logf("buffer da imagem: %08lx", r); return false; }
        if (o1.MapOnDefaultBuffers) rd = nv12; else { b.BindFlags = b.MiscFlags = 0; b.Usage = D3D11_USAGE_STAGING; b.CPUAccessFlags = D3D11_CPU_ACCESS_READ; if (FAILED(r = dev->CreateBuffer(&b, nullptr, rd.put()))) { logf("staging: %08lx", r); return false; } }
        struct { UINT p, h; float k[2]; } c = {P, (UINT)H, {1.f / W, 1.f / H}}; D3D11_BUFFER_DESC cd{}; cd.ByteWidth = sizeof c; cd.Usage = D3D11_USAGE_IMMUTABLE; cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; D3D11_SUBRESOURCE_DATA sd{}; sd.pSysMem = &c;
        D3D11_UNORDERED_ACCESS_VIEW_DESC u{}; u.Format = DXGI_FORMAT_R32_TYPELESS; u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; u.Buffer.NumElements = P * H * 3 / 8; u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        D3D11_SAMPLER_DESC sm{}; sm.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT; sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        Com<ID3D11Buffer> cb; Com<ID3D11SamplerState> ss; Com<ID3D11ComputeShader> cs;
        if (FAILED(r = dev->CreateBuffer(&cd, &sd, cb.put())) || FAILED(r = dev->CreateUnorderedAccessView(nv12, &u, uv.put())) || FAILED(r = dev->CreateSamplerState(&sm, ss.put())) || FAILED(r = dev->CreateComputeShader(kNv12, sizeof kNv12, nullptr, cs.put()))) { logf("conversao de cor: %08lx", r); return false; }
        ctx->CSSetShader(cs, nullptr, 0); ctx->CSSetConstantBuffers(0, 1, &cb.p); ctx->CSSetSamplers(0, 1, &ss.p); return true;
    }
    void dropCapture() { cap.close(); dup.reset(); if (ctx) ctx->ClearState(); copy.reset(); uv.reset(); rd.reset(); nv12.reset(); ctx.reset(); dev.reset(); out.reset(); have = false; misses = 0; }
    void tell(int way) { if (told != way) logf(way ? "captura pela duplicacao da tela" : "captura pelo Windows.Graphics.Capture"); told = way; }
    bool openDup(bool hdr) {
        // A versao 1 entrega a imagem no formato em que o jogo desenha; a antiga faz o Windows converter cada quadro.
        const DXGI_FORMAT fm[] = {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM}; Com<IDXGIOutput5> o5; HRESULT r = E_FAIL;
        if (SUCCEEDED(out->QueryInterface(__uuidof(IDXGIOutput5), o5.vput()))) r = o5->DuplicateOutput1(dev, 0, hdr ? 1 : 3, fm, dup.put());
        if (FAILED(r) && r != E_ACCESSDENIED) r = out->DuplicateOutput(dev, dup.put());
        if (SUCCEEDED(r)) { misses = 0; lastErr = 0; return true; }
        if (r != E_ACCESSDENIED && r != lastErr) logf("DuplicateOutput: %08lx", r); lastErr = r; dup.reset(); return false;
    }
    bool openScreen() {                                      // no inicio e depois de tela bloqueada, UAC, troca de resolucao...
        if (now100() < retryAt) return false;
        retryAt = now100() + 2500000; HDESK dk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS); if (!dk) return false; CloseDesktop(dk);   // tela bloqueada ou pedido de administrador: espera
        if (!dev && !initCapture()) { dropCapture(); return false; }
        Com<IDXGIOutput6> o6; DXGI_OUTPUT_DESC1 d{};
        bool hdr = SUCCEEDED(out->QueryInterface(__uuidof(IDXGIOutput6), o6.vput())) && SUCCEEDED(o6->GetDesc1(&d)) && d.ColorSpace != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        if (!oldWay && !hdr) {
            DXGI_OUTPUT_DESC m{}; out->GetDesc(&m); int k = cap.open(dev, m.Monitor, cfg.fps);
            if (k > 0) { capMiss = 0; pause = 0; cur = {}; lastImg = now100(); tell(0); return true; }
            if (k < 0) oldWay = true; else if (++capMiss < 4) return false;
        }
        if (openDup(hdr)) {                                  // fica na antiga e tenta a nova de novo mais tarde, cada vez com mais folga
            pause = std::min<int64_t>(36000000000, std::max<int64_t>(600000000, pause * 2)); newAt = hdr || oldWay ? INT64_MAX : now100() + pause; tell(1); return true; }
        if (lastErr != E_ACCESSDENIED || ++misses > 40) dropCapture();   // objetos velhos: recomeca do zero
        return false;
    }
    bool initEncoder() {
        Com<IDXGIFactory1> f; CreateDXGIFactory1(__uuidof(IDXGIFactory1), f.vput());
        Com<IDXGIAdapter1> a; bool found = false;
        for (int i = 0; f->EnumAdapters1(i, a.put()) == S_OK; i++) { DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d); if (d.VendorId == 0x10DE) { found = true; break; } }
        if (!found) { fail(L"Placa NVIDIA não encontrada."); return false; }
        HRESULT r = D3D11CreateDevice(a, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS, nullptr, 0, D3D11_SDK_VERSION, ndev.put(), nullptr, nullptr);
        if (FAILED(r)) { fail(L"Não foi possível abrir a RTX."); return false; }
        yieldGpu(ndev);
        nvdll = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto create = nvdll ? (NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*))GetProcAddress(nvdll, "NvEncodeAPICreateInstance") : nullptr;
        nv.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        if (!create || create(&nv)) { fail(L"NVENC indisponível. Atualize o driver da NVIDIA."); return false; }
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS op{}; op.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        op.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX; op.device = (ID3D11Device*)ndev; op.apiVersion = NVENCAPI_VERSION;
        NVENCSTATUS s = nv.nvEncOpenEncodeSessionEx(&op, &enc);
        if (s) { fail(fmtw(L"A RTX recusou abrir o codificador (erro %d).", s)); return false; }
        NV_ENC_PRESET_CONFIG pc{}; pc.version = NV_ENC_PRESET_CONFIG_VER; pc.presetCfg.version = NV_ENC_CONFIG_VER;
        nv.nvEncGetEncodePresetConfigEx(enc, NV_ENC_CODEC_H264_GUID, NV_ENC_PRESET_P1_GUID, NV_ENC_TUNING_INFO_HIGH_QUALITY, &pc);
        NV_ENC_CONFIG& c = pc.presetCfg;
        c.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID; c.gopLength = NVENC_INFINITE_GOPLENGTH; c.frameIntervalP = 1;   // sem quadros B
        auto& rc = c.rcParams; rc.rateControlMode = NV_ENC_PARAMS_RC_VBR; rc.averageBitRate = cfg.mbps * 1000000;
        rc.maxBitRate = rc.averageBitRate + rc.averageBitRate / 2; rc.vbvBufferSize = rc.maxBitRate; rc.vbvInitialDelay = 0;
        // AQ, lookahead e segunda passada rodam no motor 3D da RTX, o mesmo do jogo. So' o AQ custava 7 ms por quadro
        // (15% no 1% pior a 144). Sem ele: motor 3D em zero e a mesma imagem (53 contra 54 dB, com 25% menos bits).
        rc.enableAQ = rc.enableTemporalAQ = rc.enableLookahead = 0; rc.multiPass = NV_ENC_MULTI_PASS_DISABLED;
        rc.enableMinQP = 1; rc.minQP = {14, 14, 14};         // abaixo disso so' gasta disco: 34% menos bits em imagem de jogo, ainda a 51 dB
        auto& h = c.encodeCodecConfig.h264Config; h.idrPeriod = NVENC_INFINITE_GOPLENGTH; h.repeatSPSPPS = 0; h.outputAUD = 0; h.maxNumRefFrames = 1;
        auto& vui = h.h264VUIParameters; vui.videoSignalTypePresentFlag = 1; vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED; vui.colourDescriptionPresentFlag = 1;
        vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709; vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709; vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        NV_ENC_INITIALIZE_PARAMS ip{}; ip.version = NV_ENC_INITIALIZE_PARAMS_VER; ip.encodeGUID = NV_ENC_CODEC_H264_GUID; ip.presetGUID = NV_ENC_PRESET_P1_GUID;
        ip.tuningInfo = NV_ENC_TUNING_INFO_HIGH_QUALITY; ip.encodeWidth = ip.darWidth = W; ip.encodeHeight = ip.darHeight = H;
        ip.frameRateNum = cfg.fps * 5 / 4; ip.frameRateDen = 1; ip.enablePTD = 1; ip.encodeConfig = &c;
        if ((s = nv.nvEncInitializeEncoder(enc, &ip))) { fail(fmtw(L"Falha ao iniciar o NVENC (erro %d).", s)); return false; }
        NV_ENC_CREATE_INPUT_BUFFER ib{}; ib.version = NV_ENC_CREATE_INPUT_BUFFER_VER; ib.width = W; ib.height = H; ib.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
        NV_ENC_CREATE_BITSTREAM_BUFFER bb{}; bb.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        if (nv.nvEncCreateInputBuffer(enc, &ib) || nv.nvEncCreateBitstreamBuffer(enc, &bb)) { fail(L"Sem memória de vídeo para o NVENC."); return false; }
        in = ib.inputBuffer; bs = bb.bitstreamBuffer;        // um de cada basta: o quadro anterior sempre termina antes do proximo
        uint8_t hdr[512]; uint32_t n = 0; NV_ENC_SEQUENCE_PARAM_PAYLOAD sp{}; sp.version = NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER;
        sp.inBufferSize = sizeof hdr; sp.spsppsBuffer = hdr; sp.outSPSPPSPayloadSize = &n;
        if (nv.nvEncGetSequenceParams(enc, &sp)) { fail(L"NVENC não devolveu os cabeçalhos do vídeo."); return false; }
        nals(hdr, n, [&](const uint8_t* p, size_t k) { if ((p[0] & 31) == 7) sps.assign(p, p + k); if ((p[0] & 31) == 8) pps.assign(p, p + k); });
        return sps.size() > 3 && !pps.empty();
    }
    void closeEncoder() {
        if (enc) {
            if (in) nv.nvEncDestroyInputBuffer(enc, in); if (bs) nv.nvEncDestroyBitstreamBuffer(enc, bs);
            nv.nvEncDestroyEncoder(enc); enc = nullptr;
        }
        ndev.reset(); if (nvdll) FreeLibrary(nvdll); nvdll = nullptr;
    }
    template <class F> static void nals(const uint8_t* d, size_t n, F fn) {
        size_t i = 0, start = 0; bool have = false;
        auto emit = [&](size_t e) { while (e > start && d[e - 1] == 0) e--; if (e > start) fn(d + start, e - start); };
        while (i + 2 < n) {
            const uint8_t* z = (const uint8_t*)memchr(d + i, 1, n - i);
            if (!z) break;
            size_t p = z - d;
            if (p >= 2 && !d[p - 1] && !d[p - 2] && (!have || p - 2 >= start)) { if (have) emit(p - 2); start = p + 1; have = true; }
            i = p + 1;
        }
        if (have) emit(n);
    }

    // ---------------- cursor (a duplicacao entrega separado da imagem) ----------------
    Cursor cur;
    void readCursor(const DXGI_OUTDUPL_FRAME_INFO& fi) {
        if (fi.LastMouseUpdateTime.QuadPart) { cur.visible = fi.PointerPosition.Visible; if (cur.visible) { cur.x = fi.PointerPosition.Position.x; cur.y = fi.PointerPosition.Position.y; } }
        if (!fi.PointerShapeBufferSize) return;
        std::vector<uint8_t> b(fi.PointerShapeBufferSize); UINT need; DXGI_OUTDUPL_POINTER_SHAPE_INFO si;
        if (FAILED(dup->GetFramePointerShape((UINT)b.size(), b.data(), &need, &si))) return;
        cur.w = si.Width; cur.h = si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME ? si.Height / 2 : si.Height;
        cur.px.assign(cur.w * cur.h, 0); cur.inv.assign(cur.w * cur.h, 0);
        for (int y = 0; y < cur.h; y++) for (int x = 0; x < cur.w; x++) {
            int k = y * cur.w + x;
            if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
                bool a = b[y * si.Pitch + x / 8] >> (7 - x % 8) & 1, o = b[(y + cur.h) * si.Pitch + x / 8] >> (7 - x % 8) & 1;
                if (!a) cur.px[k] = o ? 0xFFFFFFFF : 0xFF000000; else if (o) cur.inv[k] = 1;
            } else {
                uint32_t v = *(uint32_t*)&b[y * si.Pitch + x * 4];
                if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) { if (v >> 24) { if (v & 0xFFFFFF) cur.inv[k] = 1; } else cur.px[k] = v | 0xFF000000; }
                else cur.px[k] = v;
            }
        }
    }
    void drawCursor(const uint8_t* sy, uint8_t* Y, uint8_t* UV, uint32_t pitch) {
        if (!cur.visible || !cur.w || !srcW) return;
        const uint8_t* su = sy + P * H;
        double k = (double)W / srcW, v = (double)H / srcH;
        int x0 = (int)floor(cur.x * k), y0 = (int)floor(cur.y * v), w = (int)(cur.w * k + .5), h = (int)(cur.h * v + .5);
        for (int y = std::max(0, y0); y < std::min(H, y0 + h); y++) for (int x = std::max(0, x0); x < std::min(W, x0 + w); x++) {
            int i = std::min(cur.h - 1, (int)((y - y0) / v)) * cur.w + std::min(cur.w - 1, (int)((x - x0) / k));
            uint32_t p = cur.px[i]; int a = p >> 24, s = sy[y * P + x];
            if (cur.inv[i]) { Y[y * pitch + x] = (uint8_t)std::min(235, std::max(16, 251 - s)); continue; }
            if (!a) continue;
            int r = p >> 16 & 255, g = p >> 8 & 255, b = p & 255;
            int yy = 16 + (47 * r + 157 * g + 16 * b) / 256;
            Y[y * pitch + x] = (uint8_t)((yy * a + s * (255 - a)) / 255);
            if (!(x & 1) && !(y & 1)) {
                int u = 128 + (-26 * r - 86 * g + 112 * b) / 256, v = 128 + (112 * r - 102 * g - 10 * b) / 256;
                size_t so = (y / 2) * P + x, d = (y / 2) * pitch + x;
                UV[d] = (uint8_t)((u * a + su[so] * (255 - a)) / 255); UV[d + 1] = (uint8_t)((v * a + su[so + 1] * (255 - a)) / 255);
            }
        }
    }

    // ---------------- thread de video ----------------
    // Um passo por quadro: recolhe o que o NVENC terminou, manda a imagem convertida no passo anterior e pega a proxima.
    // Captura nova: o Windows marca o ritmo, a thread acorda uma vez por imagem e cada quadro leva a hora em que ela foi montada.
    // Cada GPU tem um intervalo inteiro para fazer a sua parte, entao a thread nunca fica parada esperando por elas.
    bool convert(ID3D11Texture2D* tex) {
        Com<ID3D11ShaderResourceView> sv; D3D11_TEXTURE2D_DESC td; tex->GetDesc(&td); if (td.Width != (UINT)srcW || td.Height != (UINT)srcH) { logf("imagem %ux%u (formato %d) -> video %dx%d", td.Width, td.Height, td.Format, W, H); srcW = td.Width; srcH = td.Height; copy.reset(); }
        if (FAILED(dev->CreateShaderResourceView(tex, nullptr, sv.put()))) {   // GPU que nao deixa ler a imagem direto
            if (!copy) { td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.MiscFlags = td.CPUAccessFlags = 0; td.Usage = D3D11_USAGE_DEFAULT; if (FAILED(dev->CreateTexture2D(&td, nullptr, copy.put()))) return false; }
            ctx->CopyResource(copy, tex); if (FAILED(dev->CreateShaderResourceView(copy, nullptr, sv.put()))) return false;
        }
        // A saida precisa ser ligada e desligada a cada quadro: se ficar ligada, a CPU le para sempre o primeiro (medido na Intel).
        ID3D11ShaderResourceView* noS = nullptr; ID3D11UnorderedAccessView* noU = nullptr; ctx->CSSetShaderResources(0, 1, &sv.p); ctx->CSSetUnorderedAccessViews(0, 1, &uv.p, nullptr);
        ctx->Dispatch((P / 8 + 7) / 8, (H / 2 + 15) / 16, 1); ctx->CSSetShaderResources(0, 1, &noS); ctx->CSSetUnorderedAccessViews(0, 1, &noU, nullptr);
        if (rd.p != nv12.p) ctx->CopyResource(rd, nv12); ctx->Flush(); return have = true;
    }
    // 2 = imagem nova, 1 = so' o mouse mudou, 0 = nada em t (100 ns), -1 = captura perdida.
    // A imagem e' devolvida na hora: enquanto fica presa, o jogo em tela cheia trava esperando por ela.
    int grab(int64_t t) {
        int64_t end = now100() + t; bool moved = false;
        for (;;) {
            int64_t left = end - now100(); DXGI_OUTDUPL_FRAME_INFO fi{}; Com<IDXGIResource> res; HRESULT r = dup->AcquireNextFrame(left > 0 ? (UINT)((left + 9999) / 10000) : 0, &fi, res.put());
            if (r == DXGI_ERROR_WAIT_TIMEOUT) return moved; if (FAILED(r)) return -1;
            bool seen = cur.visible, img = fi.LastPresentTime.QuadPart || !have; int px = cur.x, py = cur.y; readCursor(fi); moved |= fi.PointerShapeBufferSize || seen != cur.visible || (cur.visible && (px != cur.x || py != cur.y));
            Com<ID3D11Texture2D> tex; bool ok = !img || (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), tex.vput())) && convert(tex)); tex.reset(); res.reset(); dup->ReleaseFrame(); wakes++; if (!ok) return -1; if (img) return 2;
            if (left <= 0) return moved; if (moved) end = std::min(end, now100() + std::min<int64_t>(40000, 5000000 / cfg.fps));   // o mouse avisa antes da imagem: espera um pouco por ela
        }
    }
    bool upload(const uint8_t* s, int64_t pts) {
        NV_ENC_LOCK_INPUT_BUFFER l{}; l.version = NV_ENC_LOCK_INPUT_BUFFER_VER; l.inputBuffer = in; if (nv.nvEncLockInputBuffer(enc, &l)) return false;
        uint8_t* d = (uint8_t*)l.bufferDataPtr; if (l.pitch == P) memcpy(d, s, (size_t)P * (H + H / 2)); else for (int y = 0; y < H + H / 2; y++) memcpy(d + (size_t)y * l.pitch, s + (size_t)y * P, W);
        drawCursor(s, d, d + l.pitch * H, l.pitch);
        if (g_syncTest) for (int y = 0; y < 100; y++) memset(d + (size_t)y * l.pitch, pts % 10000000 < 1000000 ? 235 : 16, 200);
        nv.nvEncUnlockInputBuffer(enc, in); return true;
    }
    bool send(int64_t pts, bool fresh) {                     // fresh = imagem nova; senao repete a que ja' esta' na RTX
        if (fresh) {
            D3D11_MAPPED_SUBRESOURCE m; if (FAILED(ctx->Map(rd, 0, D3D11_MAP_READ, 0, &m))) { dropCapture(); return true; }
            bool ok = upload((uint8_t*)m.pData, pts); ctx->Unmap(rd, 0); if (!ok) { fail(L"A RTX parou de responder."); return false; }
        }
        bool key = forceKey.exchange(false) || pts - lastKey >= GOP;
        NV_ENC_PIC_PARAMS p{}; p.version = NV_ENC_PIC_PARAMS_VER; p.inputBuffer = in; p.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12; p.inputWidth = W; p.inputHeight = H; p.inputPitch = W; p.outputBitstream = bs;
        p.pictureStruct = NV_ENC_PIC_STRUCT_FRAME; p.inputTimeStamp = pts; p.frameIdx = idx++; if (key) { p.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR; lastKey = pts; }
        if (NVENCSTATUS s = nv.nvEncEncodePicture(enc, &p)) { fail(fmtw(L"O NVENC parou (erro %d).", s)); return false; }
        sent = true; sentPts = lastPts = pts; frames++; return true;
    }
    void collect() {                                         // guarda o quadro que o NVENC terminou
        if (!sent) return; sent = false; NV_ENC_LOCK_BITSTREAM lb{}; lb.version = NV_ENC_LOCK_BITSTREAM_VER; lb.outputBitstream = bs; if (nv.nvEncLockBitstream(enc, &lb)) return;
        au.clear(); nals((uint8_t*)lb.bitstreamBufferPtr, lb.bitstreamSizeInBytes, [&](const uint8_t* p, size_t n) {
            int t = p[0] & 31; if (t >= 7 && t <= 9) return; uint8_t h[4] = {(uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n}; au.insert(au.end(), h, h + 4); au.insert(au.end(), p, p + n); });
        bool key = lb.pictureType == NV_ENC_PIC_TYPE_IDR; nv.nvEncUnlockBitstream(enc, bs); store(vq, au.data(), (uint32_t)au.size(), sentPts, key, true);
    }
    void takeShot() {                                        // miniatura para o aviso: sai daqui, sem o Windows abrir e decodificar o clipe
        D3D11_MAPPED_SUBRESOURCE m; if (FAILED(ctx->Map(rd, 0, D3D11_MAP_READ, 0, &m))) return; auto *y = (const uint8_t*)m.pData, *c = y + P * H; EngineShot s; s.w = 270; s.h = std::max(2, s.w * H / W); s.px.resize(s.w * s.h);
        for (int j = 0; j < s.h; j++) for (int i = 0; i < s.w; i++) {
            int l = -256, u = -2048, v = -2048; for (int k = 0; k < 16; k++) { int px = (i * 4 + k % 4) * W / (s.w * 4), py = (j * 4 + k / 4) * H / (s.h * 4); auto* q = c + py / 2 * P + (px & ~1); l += y[py * P + px]; u += q[0]; v += q[1]; }
            auto b = [](int x) { return (uint32_t)std::max(0, std::min(255, x >> 12)); }; l *= 298; s.px[j * s.w + i] = b(l + 459 * v) << 16 | b(l - 55 * u - 136 * v) << 8 | b(l + 541 * u); }
        ctx->Unmap(rd, 0); std::lock_guard<std::mutex> g(shotM); shot = std::move(s);
    }
    void waitShot() { for (int i = 0; i < 35 && wantShot && !quit; i++) Sleep(20); }
    void video() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED); SetThreadDescription(GetCurrentThread(), L"video"); SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);   // sem MMCSS: nao passa na frente do jogo
        HANDLE tm = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        auto at = [&](int64_t s) { return s * 10000000 / cfg.fps; }; auto slotNow = [&] { return rel() * cfg.fps / 10000000; }; int64_t slot = -1, pts = 0; bool fresh = false;
        while (!quit) {
            int64_t wait = at(slot + 1) - rel(); if (cap) cap.wait(g_syncTest ? at(1) : fresh || sent ? at(2) : have ? lastPts + KEEP - rel() : KEEP, evQuit); else if (wait > 0) { LARGE_INTEGER d; d.QuadPart = -wait; SetWaitableTimer(tm, &d, 0, nullptr, nullptr, FALSE); WaitForSingleObject(tm, 100); }
            collect(); if (fresh) { fresh = false; if (!send(pts, true)) break; }
            if (wantShot && have) { takeShot(); wantShot = false; }
            if (cap) {
                Com<ID3D11Texture2D> tex; int64_t when = 0; int lost = 0, r = cap.next(tex, when, lost); if (r > 0 && !convert(tex)) r = -1; tex.reset(); if (r < 0) { bool was = have; dropCapture(); retryAt = was ? 0 : now100() + 2500000; continue; }
                cap.done(); late += lost; if (r) { wakes++; lastImg = now100(); } if (r || (g_syncTest && have)) { pts = std::max({(int64_t)0, lastPts + 10000, r ? when - t0 : rel()}); fresh = true; }
                else if (have && rel() - lastPts >= KEEP) { collect(); if (!send(rel(), false)) break; }
                if (now100() - lastImg > 100000000) cap.close();   // 10 s sem imagem: tela parada, ou captura que morreu calada. Reabrir custa pouco e traz a imagem atual
                continue;
            }
            if (!dup) { bool ok = openScreen(); if (!ok) WaitForSingleObject(evQuit, 100); slot = std::max(slot, slotNow()); if (!ok || cap) continue; }
            if (now100() >= newAt) { dup.reset(); retryAt = 0; continue; }
            int64_t s = slotNow(); if (s > slot + 1) late += s - slot - 1;
            // Sem novidade na tela a thread dorme aqui: so' acorda quando algo muda ou para o quadro de manutencao.
            int64_t idle = g_syncTest ? 0 : sent ? at(1) : std::max<int64_t>(0, lastPts + KEEP - rel()); int g = grab(idle);
            if (g < 0) { dup.reset(); retryAt = have ? 0 : now100() + 2500000; have = false; continue; }   // perdeu a tela: reabre ja'; nem chegou a abrir direito: espera
            s = std::max(slot + 1, slotNow());
            if (g || (g_syncTest && have)) { slot = s; pts = at(s); fresh = true; }
            else if (have && at(s) - lastPts >= KEEP) { slot = s; collect(); if (!send(at(s), false)) break; }
            else slot = s - 1;                               // nada mudou: tempo parado nao conta como atraso
        }
        collect(); if (g_syncTest) logf("cpu video %.2f s, %llu capturas", cpu(), (unsigned long long)wakes);
        dropCapture(); cap.free(); CloseHandle(tm); CoUninitialize();
    }

    // ---------------- guarda no replay e na gravacao ----------------
    void store(std::deque<Pkt>& q, const uint8_t* d, uint32_t n, int64_t pts, bool key, bool video) {
        std::shared_ptr<Recorder> r; bool wake = false; if (!n) return;
        { std::lock_guard<std::mutex> l(rm);
          if (ring.blocks) {
              if (video && key) skip = false;
              if (!video || !skip) { uint64_t at = ring.head; if (ring.put(d, n, wake)) q.push_back({pts, at, n, key}); else if (video) skip = forceKey = true; }   // disco travado: recomeca no proximo quadro-chave
              uint64_t low = ring.low(); int64_t old = pts - (cfg.replaySec + 4) * 10000000LL;
              for (auto* k : {&vq, &aq}) while (!k->empty() && (k->front().off < low || k->front().pts < old)) k->pop_front();
          }
          r = rec; }
        if (wake) dcv.notify_one();
        if (r) r->push(d, n, pts, key, video);
    }
    void disk() {
        background(L"disco"); std::unique_lock<std::mutex> l(rm); bool bad = false;
        for (;;) {
            dcv.wait(l, [&] { return diskQuit || !ring.full.empty(); }); if (diskQuit) return;
            Ring::B b = ring.full.front(); l.unlock(); bool ok = ring.write(b); if (!ok && !bad) { bad = true; fail(L"O disco não aceitou o replay. Confira o espaço livre."); } l.lock();
            ring.full.pop_front(); ring.give(b.p);           // so' sai da lista depois de gravado: ate' la' o clipe le da memoria
        }
    }
    struct Reader {                                          // le o replay na ordem em que foi gravado, um bloco por vez
        Engine& e; HANDLE h; uint8_t* b = ioPages(); uint64_t id = UINT64_MAX;
        Reader(Engine& x) : e(x) { h = CreateFileW(e.ring.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr); lowIo(h); }
        ~Reader() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); if (b) VirtualFree(b, 0, MEM_RELEASE); }
        bool block(uint64_t k) {
            if (k == id) return true; if (!b) return false; id = UINT64_MAX;
            { std::lock_guard<std::mutex> l(e.rm); auto& r = e.ring; const uint8_t* m = r.cur.p && r.cur.id == k ? r.cur.p : nullptr; for (auto& x : r.full) if (x.id == k) m = x.p; if (m) { memcpy(b, m, BLK); id = k; return true; } if (r.gone(k)) return false; }
            if (!ioAt(h, false, b, BLK, k % e.ring.blocks * BLK)) return false;
            std::lock_guard<std::mutex> l(e.rm); if (e.ring.gone(k)) return false; id = k; return true;
        }
        bool get(const Pkt& p, std::vector<uint8_t>& o) { o.resize(p.size); uint64_t off = p.off; for (uint32_t i = 0; i < p.size;) { if (!block(off / BLK)) return false; uint32_t at = off % BLK, k = std::min<uint32_t>(p.size - i, BLK - at); memcpy(&o[i], b + at, k); i += k; off += k; } return true; }
    };

    // ---------------- audio ----------------
    struct Src {
        Com<IAudioClient> c; Com<IAudioCaptureClient> cap; std::wstring id; int64_t next = -1;
        void close() { if (c) c->Stop(); cap.reset(); c.reset(); id.clear(); next = -1; }
        bool open(IMMDeviceEnumerator* en, bool loop) {
            close(); Com<IMMDevice> d;
            if (FAILED(en->GetDefaultAudioEndpoint(loop ? eRender : eCapture, eConsole, d.put()))) return false;
            LPWSTR s; if (SUCCEEDED(d->GetId(&s))) { id = s; CoTaskMemFree(s); }
            if (FAILED(d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, c.vput()))) return false;
            WAVEFORMATEX f{}; f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT; f.nChannels = 2; f.nSamplesPerSec = RATE; f.wBitsPerSample = 32; f.nBlockAlign = 8; f.nAvgBytesPerSec = RATE * 8;
            HRESULT r = c->Initialize(AUDCLNT_SHAREMODE_SHARED, (loop ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0) | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 10000000, 0, &f, nullptr);
            if (FAILED(r) || FAILED(c->GetService(__uuidof(IAudioCaptureClient), cap.vput())) || FAILED(c->Start())) { logf("audio %d: %08lx", loop, r); cap.reset(); c.reset(); return false; }
            return true;
        }
    };
    static float limit(float v) { float a = fabsf(v); if (a <= .85f) return v; a = .85f + .15f * tanhf((a - .85f) / .15f); return v < 0 ? -a : a; }   // volume acima de 100% satura suave, sem estourar
    static const int MIX = RATE * 2;
    void pull(Src& s, std::vector<float>& mix, int64_t enc0, float gain) {
        while (s.cap) {
            BYTE* d; UINT32 n; DWORD fl; UINT64 qpc; HRESULT r = s.cap->GetBuffer(&d, &n, &fl, nullptr, &qpc);
            if (r == AUDCLNT_S_BUFFER_EMPTY) return;
            if (FAILED(r)) { s.close(); return; }
            int64_t at = ((int64_t)qpc - t0) * 48 / 10000;
            if (s.next < 0 || llabs(at - s.next) > RATE / 33) s.next = at;      // 30 ms de folga: absorve jitter sem estalos
            if (!(fl & AUDCLNT_BUFFERFLAGS_SILENT)) {
                float* p = (float*)d;
                for (UINT32 i = 0; i < n; i++) { int64_t k = s.next + i; if (k < enc0 || k >= enc0 + MIX) continue; float* m = &mix[k % MIX * 2]; m[0] += p[i * 2] * gain; m[1] += p[i * 2 + 1] * gain; }
            }
            s.next += n; s.cap->ReleaseBuffer(n);
        }
    }
    void audio() {
        background(L"audio"); CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
        Com<IMMDeviceEnumerator> en; CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), en.vput());
        static const GUID kAac = {0x93AF0C51, 0x2275, 0x45d2, {0xA3, 0x5B, 0xF2, 0xBA, 0x21, 0xCA, 0xED, 0x00}};
        Com<IMFTransform> aac; HRESULT r = CoCreateInstance(kAac, nullptr, CLSCTX_ALL, __uuidof(IMFTransform), aac.vput());
        auto type = [&](bool o) { Com<IMFMediaType> t; MFCreateMediaType(t.put()); t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); t->SetGUID(MF_MT_SUBTYPE, o ? MFAudioFormat_AAC : MFAudioFormat_PCM);
            t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, RATE); t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
            if (o) t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000); else { t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4); t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, RATE * 4); } return t; };
        if (SUCCEEDED(r)) { r = aac->SetOutputType(0, type(true), 0); if (SUCCEEDED(r)) r = aac->SetInputType(0, type(false), 0); }
        if (FAILED(r) || !en) { logf("AAC: %08lx", r); if (ev.warned) ev.warned(L"Áudio indisponível: o clipe sairá sem som."); audioPts = INT64_MAX; CoUninitialize(); return; }
        aac->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        Com<IMFSample> si, so; Com<IMFMediaBuffer> bi, bo; MFCreateMemoryBuffer(4096, bi.put()); MFCreateMemoryBuffer(8192, bo.put());
        MFCreateSample(si.put()); si->AddBuffer(bi); MFCreateSample(so.put()); so->AddBuffer(bo); bi->SetCurrentLength(4096);
        std::vector<float> mix(MIX * 2); Src s, m; int64_t pos = 0, outN = 0, check = 0;
        while (WaitForSingleObject(evQuit, 200) == WAIT_TIMEOUT) {   // o Windows guarda 1 s de som; 5 leituras por segundo sobram
            if (now100() > check) {                          // a cada 2 s: dispositivo padrao mudou?
                check = now100() + 20000000;
                for (int k = 0; k < 2; k++) {
                    Src& x = k ? m : s; bool want = k ? mic : sys;
                    if (!want) { x.close(); continue; }
                    Com<IMMDevice> d; std::wstring id; LPWSTR w;
                    if (SUCCEEDED(en->GetDefaultAudioEndpoint(k ? eCapture : eRender, eConsole, d.put())) && SUCCEEDED(d->GetId(&w))) { id = w; CoTaskMemFree(w); }
                    if (id.empty()) x.close(); else if (!x.c || id != x.id) x.open(en, !k);
                }
            }
            pull(s, mix, pos, sys ? sysGain.load() : 0.f); pull(m, mix, pos, mic ? micGain.load() : 0.f);
            int64_t target = (now100() - t0) * 48 / 10000 - RATE / 5;
            for (; pos + 1024 <= target; pos += 1024) {
                if (g_syncTest) for (int i = 0; i < 1024; i++) if ((pos + i) % RATE < RATE / 10) mix[(pos + i) % MIX * 2] += .3f * (float)sin((pos + i) * .1309);
                BYTE* d; bi->Lock(&d, nullptr, nullptr); int16_t* o = (int16_t*)d;
                for (int i = 0; i < 2048; i++) { float& v = mix[(pos * 2 + i) % (MIX * 2)]; o[i] = (int16_t)(limit(v) * 32767); v = 0; }
                bi->Unlock(); si->SetSampleTime(pos * 10000 / 48); si->SetSampleDuration(213333);
                aac->ProcessInput(0, si, 0);
                for (;;) {
                    MFT_OUTPUT_DATA_BUFFER ob{}; ob.pSample = so; DWORD st; bo->SetCurrentLength(0);
                    if (FAILED(aac->ProcessOutput(0, 1, &ob, &st))) break;
                    DWORD len; bo->Lock(&d, nullptr, &len); int64_t pts = (outN++ * 1024 - AAC_DELAY) * 10000 / 48;
                    if (len) store(aq, d, len, pts, true, false);
                    bo->Unlock(); audioPts = pts;
                }
            }
        }
        s.close(); m.close();
        if (g_syncTest) logf("cpu audio %.2f s", cpu());
        }
        CoUninitialize();
    }

    // ---------------- controle ----------------
    bool start() {
        MFStartup(MF_VERSION, MFSTARTUP_LITE);
        if (!findOutputSize()) { fail(L"Nenhuma tela encontrada."); return false; }
        if (!initEncoder()) return false;
        if (cfg.replayOn) {
            if (!ring.open((uint64_t)(cfg.replaySec + 4) * (cfg.mbps * 1100000ull + 200000) / 8 + (32u << 20))) { fail(L"Não foi possível criar o buffer de replay no disco. Confira o espaço livre."); return false; }
        }
        setAudio(cfg); oldWay = cfg.oldCapture; t0 = now100(); up = true;
        tVid = std::thread([this] { video(); }); tAud = std::thread([this] { audio(); }); if (ring.blocks) tDisk = std::thread([this] { disk(); });
        logf("motor ligado: %dx%d @%d, %d Mbps, replay %d s", W, H, cfg.fps, cfg.mbps, cfg.replayOn ? cfg.replaySec : 0);
        return true;
    }
    bool findOutputSize() {
        Com<IDXGIAdapter1> a; if (!findOutput(a)) return false;
        DXGI_OUTPUT_DESC d; out->GetDesc(&d); W = (d.DesktopCoordinates.right - d.DesktopCoordinates.left) & ~1; H = (d.DesktopCoordinates.bottom - d.DesktopCoordinates.top) & ~1;
        // um jogo pode ter trocado a resolucao: o video usa sempre a da Area de Trabalho
        DEVMODEW m{}; m.dmSize = sizeof m; if (EnumDisplaySettingsW(d.DeviceName, ENUM_REGISTRY_SETTINGS, &m) && m.dmPelsWidth >= 640 && m.dmPelsHeight >= 480) { W = m.dmPelsWidth & ~1; H = m.dmPelsHeight & ~1; }
        P = (W + 15) & ~15; out.reset(); return W > 0 && H > 0;
    }
    void stop() {
        stopRecord();
        { std::lock_guard<std::mutex> l(jobsM); for (auto& j : jobs) if (j.joinable()) j.join(); jobs.clear(); }   // termina clipes em andamento
        quit = true; SetEvent(evQuit); { std::lock_guard<std::mutex> l(rm); diskQuit = true; } dcv.notify_all();
        for (auto* t : {&tVid, &tDisk, &tAud}) if (t->joinable()) t->join();
        closeEncoder(); ring.close(); if (up) logf("motor desligado (%llu quadros, %llu atrasados)", (unsigned long long)frames, (unsigned long long)late);
        up = false; MFShutdown();
    }
    void setAudio(const Config& c) { sysGain = c.sysVol / 100.f; micGain = c.micVol / 100.f; sys = c.sysAudio; mic = c.mic; }
    int64_t rel() { return now100() - t0; }
    void waitAudio(int64_t t) { for (int i = 0; i < 50 && audioPts < t && !quit; i++) Sleep(20); }

    bool saveClip(const std::wstring& path) {
        if (!up || !ring.blocks) return false;
        int64_t end = rel();
        { std::lock_guard<std::mutex> l(rm); if (vq.empty()) return false; }
        wantShot = true; std::lock_guard<std::mutex> l(jobsM);
        jobs.emplace_back([this, path, end] {
            waitAudio(end);
            struct It { Pkt p; bool video; }; std::vector<It> v; int64_t from = end - cfg.replaySec * 10000000LL, base = -1;
            { std::lock_guard<std::mutex> l(rm);
              size_t k = 0, a = 0; bool any = false;         // ultimo quadro-chave antes do inicio pedido (ou o primeiro que houver)
              for (size_t i = 0; i < vq.size(); i++) if (vq[i].key && (!any || vq[i].pts <= from)) { k = i; any = true; }
              if (any) { base = vq[k].pts; while (a < aq.size() && aq[a].pts < base - 106666) a++;
                  while (k < vq.size() || a < aq.size()) {   // video e audio na ordem em que estao no disco: leitura corrida
                      bool vid = a >= aq.size() || (k < vq.size() && vq[k].off < aq[a].off); const Pkt& p = vid ? vq[k++] : aq[a++]; if (p.pts <= end) v.push_back({p, vid}); } } }
            background(L"clipe"); Mp4Writer w; std::vector<uint8_t> b; Reader rd(*this);
            bool opened = !v.empty() && w.open(path, W, H, cfg.fps, sps, pps, false), ok = opened;
            for (size_t i = 0; ok && i < v.size(); i++) { ok = rd.get(v[i].p, b); if (ok && v[i].video) w.video(b.data(), b.size(), v[i].p.pts - base, v[i].p.key); else if (ok) w.audio(b.data(), b.size()); }
            if (opened) ok = w.close(end - base) && ok;
            if (!ok && opened) DeleteFileW(path.c_str());
            logf("clipe %s: %ls", ok ? "salvo" : "FALHOU", path.c_str());
            waitShot(); if (ev.clipSaved) ev.clipSaved(ok, path);
        });
        return true;
    }
    bool startRecord(const std::wstring& path) {
        if (!up || rec) return false;
        auto r = std::make_shared<Recorder>(); r->path = path;
        if (!r->mp4.open(path, W, H, cfg.fps, sps, pps, true)) return false;
        r->th = std::thread([p = r.get()] { p->run(); });
        { std::lock_guard<std::mutex> l(rm); rec = r; recStart = rel(); } forceKey = true; return true;
    }
    void stopRecord() {
        std::shared_ptr<Recorder> r; { std::lock_guard<std::mutex> l(rm); r = rec; } if (!r) return;
        int64_t end = rel(); wantShot = true; { std::lock_guard<std::mutex> l(rm); r->stopAt = end; } waitAudio(end);
        { std::lock_guard<std::mutex> l(rm); rec.reset(); }
        { std::lock_guard<std::mutex> l(r->m); r->closing = true; } r->cv.notify_all(); r->th.join();
        bool ok = r->mp4.close(end - r->base) && r->base >= 0; if (r->overflow) logf("gravacao: disco lento, houve cortes");
        logf("gravacao %s: %ls", ok ? "salva" : "FALHOU", r->path.c_str());
        waitShot(); if (ev.recordStopped) ev.recordStopped(ok, r->path);
    }
};
std::unique_ptr<Engine> g; std::recursive_mutex gm;
}

bool engineStart(const Config& c, const EngineEvents& ev) {
    std::lock_guard<std::recursive_mutex> l(gm); engineStop();
    g.reset(new Engine); g->cfg = c; g->ev = ev;
    if (!g->start()) { engineStop(); return false; }
    return true;
}
void engineStop() { std::lock_guard<std::recursive_mutex> l(gm); if (g) { g->stop(); g.reset(); } }
bool engineRunning() { std::lock_guard<std::recursive_mutex> l(gm); return g && g->up; }
void engineSetAudio(const Config& c) { std::lock_guard<std::recursive_mutex> l(gm); if (g) g->setAudio(c); }
bool engineSaveClip(const std::wstring& p) { std::lock_guard<std::recursive_mutex> l(gm); return g && g->saveClip(p); }
bool engineRecordStart(const std::wstring& p) { std::lock_guard<std::recursive_mutex> l(gm); return g && g->startRecord(p); }
void engineRecordStop() { std::lock_guard<std::recursive_mutex> l(gm); if (g) g->stopRecord(); }
EngineShot engineShot() { std::lock_guard<std::mutex> l(shotM); return std::move(shot); }
EngineStats engineStats() {
    EngineStats s; std::unique_lock<std::recursive_mutex> l(gm, std::try_to_lock); if (!l || !g || !g->up) return s;
    std::lock_guard<std::mutex> k(g->rm); s.running = true; s.width = g->W; s.height = g->H; s.frames = g->frames; s.late = g->late;
    if (!g->vq.empty()) { s.bufferedSec = std::min<double>(g->cfg.replaySec, (g->vq.back().pts - g->vq.front().pts) / 1e7); s.bufferMB = std::min(g->ring.head, g->ring.blocks * BLK) / 1048576.0; }
    if (g->rec) { s.recording = true; s.recordSec = (g->rel() - g->recStart) / 1e7; }
    return s;
}
std::vector<MonitorInfo> listMonitors() {
    std::vector<MonitorInfo> v; Com<IDXGIFactory1> f; CreateDXGIFactory1(__uuidof(IDXGIFactory1), f.vput()); Com<IDXGIAdapter1> a; Com<IDXGIOutput> o;
    for (int i = 0; f && f->EnumAdapters1(i, a.put()) == S_OK; i++) for (int j = 0; a->EnumOutputs(j, o.put()) == S_OK; j++) {
        DXGI_OUTPUT_DESC d; o->GetDesc(&d); v.push_back({d.DeviceName, int(d.DesktopCoordinates.right - d.DesktopCoordinates.left), int(d.DesktopCoordinates.bottom - d.DesktopCoordinates.top)}); }
    return v;
}
