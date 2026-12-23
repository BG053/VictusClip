// Captura -> RTX (NVENC) -> buffer de replay / gravacao.
// Em notebook hibrido a tela pertence a GPU Intel; por isso a imagem e' capturada e convertida para NV12
// la', e so' os 3 MB do quadro ja' convertido vao para a RTX codificar em hardware dedicado.
#include "engine.h"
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

bool g_syncTest = false;
namespace {
const int RATE = 48000;
const int AAC_DELAY = 0;                                    // medido com --sync: o codificador AAC do Windows sai alinhado
const int NBUF = 4;

// ---------- buffer circular em arquivo temporario (fica no cache do Windows; some ao fechar) ----------
static void yieldGpu(ID3D11Device* d) { Com<IDXGIDevice> x; if (d && SUCCEEDED(d->QueryInterface(__uuidof(IDXGIDevice), x.vput()))) x->SetGPUThreadPriority(-7); }   // o jogo sempre primeiro
struct Ring {
    HANDLE f = INVALID_HANDLE_VALUE; uint64_t cap = 0, head = 0;
    bool open(uint64_t c) {
        cap = c; head = 0;
        std::wstring p = appDataDir() + fmtw(L"\\replay-%lu.tmp", GetCurrentProcessId());
        f = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED, nullptr);
        return f != INVALID_HANDLE_VALUE;
    }
    void close() { if (f != INVALID_HANDLE_VALUE) CloseHandle(f); f = INVALID_HANDLE_VALUE; }
    bool io(uint64_t off, void* d, uint32_t n, bool wr) {
        uint8_t* p = (uint8_t*)d;
        while (n) {
            uint64_t at = off % cap; uint32_t k = (uint32_t)std::min<uint64_t>(n, cap - at); DWORD done = 0;
            OVERLAPPED o{}; o.Offset = (DWORD)at; o.OffsetHigh = (DWORD)(at >> 32);
            if (!(wr ? WriteFile(f, p, k, &done, &o) : ReadFile(f, p, k, &done, &o)) || done != k) return false;
            p += k; off += k; n -= k;
        }
        return true;
    }
};
struct Pkt { int64_t pts; uint64_t off; uint32_t size; bool key; };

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
        for (;;) {
            Item it;
            { std::unique_lock<std::mutex> l(m); cv.wait(l, [&] { return closing || !q.empty(); });
              if (q.empty()) break; it = std::move(q.front()); q.pop_front(); qBytes -= it.d.size(); }
            if (it.video) mp4.video(it.d.data(), it.d.size(), it.pts, it.key); else mp4.audio(it.d.data(), it.d.size());
        }
    }
};

struct Cursor { bool visible = false; int x = 0, y = 0, w = 0, h = 0; std::vector<uint32_t> px; std::vector<uint8_t> inv; };

struct Engine {
    Config cfg; EngineEvents ev;
    std::atomic<bool> quit{false}, up{false}, forceKey{false}, sys{true}, mic{false}; std::atomic<float> sysGain{1}, micGain{1};
    std::thread tCap, tOut, tAud; std::vector<std::thread> jobs; std::mutex jobsM;
    int64_t t0 = 0; int W = 0, H = 0;
    // Intel (ou a GPU dona da tela)
    Com<IDXGIOutput1> out; Com<ID3D11Device> dev; Com<ID3D11DeviceContext> ctx; Com<IDXGIOutputDuplication> dup;
    Com<ID3D11VideoDevice> vdev; Com<ID3D11VideoContext> vctx; Com<ID3D11VideoProcessorEnumerator> vpe; Com<ID3D11VideoProcessor> vp;
    Com<ID3D11Texture2D> nv12, stage, copyTex; Com<ID3D11VideoProcessorOutputView> vout; int srcW = 0, srcH = 0; RECT dst{};
    bool held = false, mapped = false; D3D11_MAPPED_SUBRESOURCE map{};
    // RTX
    Com<ID3D11Device> ndev; HMODULE nvdll = nullptr; NV_ENCODE_API_FUNCTION_LIST nv{}; void* enc = nullptr;
    NV_ENC_INPUT_PTR in[NBUF]{}; NV_ENC_OUTPUT_PTR bs[NBUF]{}; std::vector<uint8_t> sps, pps;
    std::mutex qm; std::condition_variable qcv; struct Job { int i; int64_t pts; bool stop; int src; }; std::deque<Job> work; bool busy[NBUF]{}; int inUse[NBUF]{};
    // buffer
    std::mutex rm; Ring ring; std::deque<Pkt> vq, aq; std::shared_ptr<Recorder> rec; int64_t recStart = 0;
    std::atomic<uint64_t> frames{0}, late{0}; std::atomic<int64_t> audioPts{0};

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
        Com<IDXGIAdapter1> ad;
        if (!findOutput(ad)) return false;
        HRESULT r = D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                      nullptr, 0, D3D11_SDK_VERSION, dev.put(), nullptr, ctx.put());
        if (FAILED(r)) { logf("device da tela: %08lx", r); return false; }
        Com<IDXGIDevice> dd; if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), dd.vput()))) dd->SetGPUThreadPriority(0);
        dev->QueryInterface(__uuidof(ID3D11VideoDevice), vdev.vput()); ctx->QueryInterface(__uuidof(ID3D11VideoContext), vctx.vput());
        if (!vdev || !vctx) return false;
        D3D11_TEXTURE2D_DESC t{}; t.Width = W; t.Height = H; t.MipLevels = t.ArraySize = 1; t.Format = DXGI_FORMAT_NV12; t.SampleDesc.Count = 1;
        t.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(r = dev->CreateTexture2D(&t, nullptr, nv12.put()))) { logf("nv12: %08lx", r); return false; }
        t.BindFlags = 0; t.Usage = D3D11_USAGE_STAGING; t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(r = dev->CreateTexture2D(&t, nullptr, stage.put()))) { logf("staging: %08lx", r); return false; }
        return true;
    }
    void unmap() { if (mapped) { ctx->Unmap(stage, 0); mapped = false; } }
    void dropCapture() {
        unmap(); if (dup && held) dup->ReleaseFrame(); held = false;
        dup.reset(); vout.reset(); vp.reset(); vpe.reset(); copyTex.reset(); srcW = 0;
        nv12.reset(); stage.reset(); vctx.reset(); vdev.reset(); ctx.reset(); dev.reset(); out.reset();
    }
    bool initVp(int w, int h) {                              // BGRA -> NV12 BT.709, mantendo proporcao
        if (srcW == w && srcH == h && vp) return true;
        vout.reset(); vp.reset(); vpe.reset(); copyTex.reset();
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC c{}; c.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        c.InputFrameRate = c.OutputFrameRate = {60, 1}; c.InputWidth = w; c.InputHeight = h; c.OutputWidth = W; c.OutputHeight = H;
        c.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
        if (FAILED(vdev->CreateVideoProcessorEnumerator(&c, vpe.put())) || FAILED(vdev->CreateVideoProcessor(vpe, 0, vp.put()))) return false;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{}; od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (FAILED(vdev->CreateVideoProcessorOutputView(nv12, vpe, &od, vout.put()))) return false;
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE ci{}, co{}; co.YCbCr_Matrix = 1; co.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        ci.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
        vctx->VideoProcessorSetStreamColorSpace(vp, 0, &ci); vctx->VideoProcessorSetOutputColorSpace(vp, &co);
        vctx->VideoProcessorSetStreamAutoProcessingMode(vp, 0, FALSE);
        vctx->VideoProcessorSetStreamFrameFormat(vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        double k = std::min((double)W / w, (double)H / h); int dw = (int)(w * k + .5) & ~1, dh = (int)(h * k + .5) & ~1;
        dst.left = ((W - dw) / 2) & ~1; dst.top = ((H - dh) / 2) & ~1; dst.right = dst.left + dw; dst.bottom = dst.top + dh;
        RECT s{0, 0, w, h}, full{0, 0, W, H};
        vctx->VideoProcessorSetStreamSourceRect(vp, 0, TRUE, &s); vctx->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &dst);
        vctx->VideoProcessorSetOutputTargetRect(vp, TRUE, &full);
        srcW = w; srcH = h; return true;
    }
    bool initEncoder() {
        Com<IDXGIFactory1> f; CreateDXGIFactory1(__uuidof(IDXGIFactory1), f.vput());
        Com<IDXGIAdapter1> a; bool found = false;
        for (int i = 0; f->EnumAdapters1(i, a.put()) == S_OK; i++) { DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d); if (d.VendorId == 0x10DE) { found = true; break; } }
        if (!found) { fail(L"Placa NVIDIA não encontrada."); return false; }
        HRESULT r = D3D11CreateDevice(a, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, ndev.put(), nullptr, nullptr);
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
        nv.nvEncGetEncodePresetConfigEx(enc, NV_ENC_CODEC_H264_GUID, cfg.fps > 60 ? NV_ENC_PRESET_P1_GUID : NV_ENC_PRESET_P2_GUID, NV_ENC_TUNING_INFO_HIGH_QUALITY, &pc);
        NV_ENC_CONFIG& c = pc.presetCfg;
        c.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID; c.gopLength = NVENC_INFINITE_GOPLENGTH; c.frameIntervalP = 1;   // sem quadros B
        auto& rc = c.rcParams; rc.rateControlMode = NV_ENC_PARAMS_RC_VBR; rc.averageBitRate = cfg.mbps * 1000000;
        rc.maxBitRate = rc.averageBitRate + rc.averageBitRate / 2; rc.vbvBufferSize = rc.maxBitRate; rc.vbvInitialDelay = 0;
        rc.enableAQ = 1; rc.enableLookahead = 0; rc.enableTemporalAQ = 0; rc.multiPass = NV_ENC_MULTI_PASS_DISABLED;   // nada que use CUDA (roubaria do jogo)
        auto& h = c.encodeCodecConfig.h264Config; h.idrPeriod = NVENC_INFINITE_GOPLENGTH; h.repeatSPSPPS = 0; h.outputAUD = 0;
        auto& vui = h.h264VUIParameters; vui.videoSignalTypePresentFlag = 1; vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED; vui.colourDescriptionPresentFlag = 1;
        vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709; vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709; vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        NV_ENC_INITIALIZE_PARAMS ip{}; ip.version = NV_ENC_INITIALIZE_PARAMS_VER; ip.encodeGUID = NV_ENC_CODEC_H264_GUID; ip.presetGUID = cfg.fps > 60 ? NV_ENC_PRESET_P1_GUID : NV_ENC_PRESET_P2_GUID;
        ip.tuningInfo = NV_ENC_TUNING_INFO_HIGH_QUALITY; ip.encodeWidth = ip.darWidth = W; ip.encodeHeight = ip.darHeight = H;
        ip.frameRateNum = cfg.fps; ip.frameRateDen = 1; ip.enablePTD = 1; ip.encodeConfig = &c;
        if ((s = nv.nvEncInitializeEncoder(enc, &ip))) { fail(fmtw(L"Falha ao iniciar o NVENC (erro %d).", s)); return false; }
        for (int i = 0; i < NBUF; i++) {
            NV_ENC_CREATE_INPUT_BUFFER ib{}; ib.version = NV_ENC_CREATE_INPUT_BUFFER_VER; ib.width = W; ib.height = H; ib.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
            NV_ENC_CREATE_BITSTREAM_BUFFER bb{}; bb.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
            if (nv.nvEncCreateInputBuffer(enc, &ib) || nv.nvEncCreateBitstreamBuffer(enc, &bb)) { fail(L"Sem memória de vídeo para o NVENC."); return false; }
            in[i] = ib.inputBuffer; bs[i] = bb.bitstreamBuffer;
        }
        uint8_t hdr[512]; uint32_t n = 0; NV_ENC_SEQUENCE_PARAM_PAYLOAD sp{}; sp.version = NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER;
        sp.inBufferSize = sizeof hdr; sp.spsppsBuffer = hdr; sp.outSPSPPSPayloadSize = &n;
        if (nv.nvEncGetSequenceParams(enc, &sp)) { fail(L"NVENC não devolveu os cabeçalhos do vídeo."); return false; }
        nals(hdr, n, [&](const uint8_t* p, size_t k) { if ((p[0] & 31) == 7) sps.assign(p, p + k); if ((p[0] & 31) == 8) pps.assign(p, p + k); });
        return sps.size() > 3 && !pps.empty();
    }
    void closeEncoder() {
        if (enc) {
            for (int i = 0; i < NBUF; i++) { if (in[i]) nv.nvEncDestroyInputBuffer(enc, in[i]); if (bs[i]) nv.nvEncDestroyBitstreamBuffer(enc, bs[i]); }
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
    void drawCursor(uint8_t* Y, uint8_t* UV, uint32_t pitch) {
        if (!cur.visible || !cur.w || !srcW) return;
        const uint8_t* sy = (uint8_t*)map.pData; const uint8_t* su = sy + map.RowPitch * H;
        double k = (double)(dst.right - dst.left) / srcW;
        int x0 = dst.left + (int)floor(cur.x * k), y0 = dst.top + (int)floor(cur.y * k), w = (int)(cur.w * k + .5), h = (int)(cur.h * k + .5);
        for (int y = std::max(0, y0); y < std::min(H, y0 + h); y++) for (int x = std::max(0, x0); x < std::min(W, x0 + w); x++) {
            int i = std::min(cur.h - 1, (int)((y - y0) / k)) * cur.w + std::min(cur.w - 1, (int)((x - x0) / k));
            uint32_t p = cur.px[i]; int a = p >> 24, s = sy[y * map.RowPitch + x];
            if (cur.inv[i]) { Y[y * pitch + x] = (uint8_t)std::min(235, std::max(16, 251 - s)); continue; }
            if (!a) continue;
            int r = p >> 16 & 255, g = p >> 8 & 255, b = p & 255;
            int yy = 16 + (47 * r + 157 * g + 16 * b) / 256;
            Y[y * pitch + x] = (uint8_t)((yy * a + s * (255 - a)) / 255);
            if (!(x & 1) && !(y & 1)) {
                int u = 128 + (-26 * r - 86 * g + 112 * b) / 256, v = 128 + (112 * r - 102 * g - 10 * b) / 256;
                size_t so = (y / 2) * map.RowPitch + x, d = (y / 2) * pitch + x;
                UV[d] = (uint8_t)((u * a + su[so] * (255 - a)) / 255); UV[d + 1] = (uint8_t)((v * a + su[so + 1] * (255 - a)) / 255);
            }
        }
    }

    // ---------------- thread de captura ----------------
    // 1 = quadro novo, 0 = nada mudou, -1 = captura perdida
    // O quadro e' solto assim que foi copiado: enquanto esta' preso o Windows nao entrega outro, e metade do video sairia repetida.
    void letGo() { if (held) { dup->ReleaseFrame(); held = false; } }
    int grab() { int r = grabFrame(); letGo(); return r; }
    int grabFrame() {
        DXGI_OUTDUPL_FRAME_INFO fi{}; Com<IDXGIResource> res; bool moved = false; int64_t end = now100() + std::min(40000, 5000000 / cfg.fps);
        for (;;) {                                           // so' o mouse andou: anota e continua esperando a imagem
            int64_t left = end - now100(); HRESULT r = dup->AcquireNextFrame(left > 0 ? (UINT)((left + 9999) / 10000) : 0, &fi, res.put());
            if (r == DXGI_ERROR_WAIT_TIMEOUT) return moved;
            if (FAILED(r)) return -1;
            held = true; bool before = cur.visible; int px = cur.x, py = cur.y; readCursor(fi);
            moved |= fi.PointerShapeBufferSize || before != cur.visible || (cur.visible && (px != cur.x || py != cur.y));
            if (fi.LastPresentTime.QuadPart || !mapped) break;
            res.reset(); letGo(); if (left <= 0) return moved;
        }
        Com<ID3D11Texture2D> tex; if (FAILED(res->QueryInterface(__uuidof(ID3D11Texture2D), tex.vput()))) return -1;
        D3D11_TEXTURE2D_DESC td; tex->GetDesc(&td);
        if (!initVp(td.Width, td.Height)) { logf("video processor falhou"); return -1; }
        if (!copyTex) { td.BindFlags = D3D11_BIND_RENDER_TARGET; td.MiscFlags = 0; td.CPUAccessFlags = 0; td.Usage = D3D11_USAGE_DEFAULT; if (FAILED(dev->CreateTexture2D(&td, nullptr, copyTex.put()))) return -1; }
        ctx->CopyResource(copyTex, tex); ctx->Flush(); tex.reset(); res.reset(); letGo();   // copia e solta ja': com a imagem presa o jogo trava (medido: 265 -> 174 fps)
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id{}; id.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D; Com<ID3D11VideoProcessorInputView> iv;
        if (FAILED(vdev->CreateVideoProcessorInputView(copyTex, vpe, &id, iv.put()))) return -1;
        D3D11_VIDEO_PROCESSOR_STREAM st{}; st.Enable = TRUE; st.pInputSurface = iv;
        unmap();
        if (FAILED(vctx->VideoProcessorBlt(vp, vout, 0, 1, &st))) return -1;
        ctx->CopyResource(stage, nv12);
        if (FAILED(ctx->Map(stage, 0, D3D11_MAP_READ, 0, &map))) return -1;
        mapped = true; return 1;
    }
    bool upload(int i, int64_t pts) {
        NV_ENC_LOCK_INPUT_BUFFER l{}; l.version = NV_ENC_LOCK_INPUT_BUFFER_VER; l.inputBuffer = in[i];
        if (nv.nvEncLockInputBuffer(enc, &l)) return false;
        uint8_t* d = (uint8_t*)l.bufferDataPtr; const uint8_t* s = (uint8_t*)map.pData; uint8_t* uv = d + l.pitch * H;
        if (l.pitch == map.RowPitch) memcpy(d, s, (size_t)l.pitch * (H + H / 2));
        else for (int y = 0; y < H + H / 2; y++) memcpy(d + (size_t)y * l.pitch, s + (size_t)y * map.RowPitch, W);
        drawCursor(d, uv, l.pitch);
        if (g_syncTest) for (int y = 0; y < 100; y++) memset(d + (size_t)y * l.pitch, pts % 10000000 < 1000000 ? 235 : 16, 200);
        nv.nvEncUnlockInputBuffer(enc, in[i]); return true;
    }
    void capture() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);   // sem MMCSS: a captura nao passa na frente do jogo
        HANDLE tm = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        int64_t n = 0, lastKey = -1000000000, lastChange = 0, retryAt = 0, lastPts = -1; int slot = 0, last = -1; uint32_t idx = 0; bool dirty = false;
        while (!quit) {
            int64_t due = t0 + n * 10000000 / cfg.fps, now = now100();
            if (due > now) { LARGE_INTEGER d; d.QuadPart = now - due; SetWaitableTimer(tm, &d, 0, nullptr, nullptr, FALSE); WaitForSingleObject(tm, 100); }
            else if (now - due > 10000000 / cfg.fps) { int64_t m = (now - t0) * cfg.fps / 10000000; late += m - n; n = m; }
            int64_t pts = n * 10000000 / cfg.fps; n++;
            if (!dup) {                                      // tela bloqueada, UAC, troca de resolucao...
                if (now100() < retryAt) continue;
                retryAt = now100() + 2500000;
                if (!dev && !initCapture()) { dropCapture(); continue; }
                HRESULT r = out->DuplicateOutput(dev, dup.put());
                if (FAILED(r)) { if (r != E_ACCESSDENIED) logf("DuplicateOutput: %08lx", r); dropCapture(); continue; }
            }
            int g = grab();
            if (g < 0) { dropCapture(); retryAt = 0; continue; }
            if (g) { dirty = true; lastChange = pts; }
            if (!mapped) continue;
            // Tela parada: 15 quadros/s bastam, a GPU quase nao trabalha.
            bool key = forceKey.exchange(false) || pts - lastKey >= 20000000;
            if (g_syncTest) dirty = true;
            if (!dirty && !key && pts - lastChange > 5000000 && pts - lastPts < 666000) continue;
            { std::unique_lock<std::mutex> l(qm);
              if (!qcv.wait_for(l, std::chrono::milliseconds(200), [&] { return (!busy[slot] && (!(dirty || last < 0) || !inUse[slot])) || quit; })) { late++; if (key) forceKey = true; continue; }
              if (quit) break; }
            if (dirty || last < 0) { if (!upload(slot, pts)) { fail(L"A RTX parou de responder."); break; } last = slot; dirty = false; }
            NV_ENC_PIC_PARAMS p{}; p.version = NV_ENC_PIC_PARAMS_VER; p.inputBuffer = in[last]; p.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
            p.inputWidth = W; p.inputHeight = H; p.inputPitch = W; p.outputBitstream = bs[slot]; p.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
            p.inputTimeStamp = pts; p.frameIdx = idx++; if (key) { p.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR; lastKey = pts; }
            NVENCSTATUS s = nv.nvEncEncodePicture(enc, &p);
            if (s) { fail(fmtw(L"O NVENC parou (erro %d).", s)); break; }
            lastPts = pts; frames++;
            { std::lock_guard<std::mutex> l(qm); busy[slot] = true; inUse[last]++; work.push_back({slot, pts, false, last}); }
            qcv.notify_all(); slot = (slot + 1) % NBUF;
            if (slot == last) dirty = true;                  // nao reutiliza o buffer que vai ser sobrescrito
        }
        { std::lock_guard<std::mutex> l(qm); work.push_back({0, 0, true, 0}); } qcv.notify_all();
        if (g_syncTest) logf("cpu captura %.2f s", cpu());
        dropCapture(); CloseHandle(tm); CoUninitialize();
    }

    // ---------------- saida do NVENC ----------------
    void store(std::deque<Pkt>& q, const uint8_t* d, uint32_t n, int64_t pts, bool key, bool video) {
        std::shared_ptr<Recorder> r;
        { std::lock_guard<std::mutex> l(rm);
          if (ring.cap) {
              if (ring.io(ring.head, (void*)d, n, true)) { q.push_back({pts, ring.head, n, key}); ring.head += n; }
              uint64_t low = ring.head > ring.cap ? ring.head - ring.cap : 0; int64_t old = pts - (cfg.replaySec + 4) * 10000000LL;
              for (auto* k : {&vq, &aq}) while (!k->empty() && (k->front().off < low || k->front().pts < old)) k->pop_front();
          }
          r = rec; }
        if (r) r->push(d, n, pts, key, video);
    }
    void output() {
        std::vector<uint8_t> au;
        for (;;) {
            Job j; { std::unique_lock<std::mutex> l(qm); qcv.wait(l, [&] { return !work.empty(); }); j = work.front(); work.pop_front(); }
            if (j.stop) { if (g_syncTest) logf("cpu saida %.2f s", cpu()); break; }
            NV_ENC_LOCK_BITSTREAM lb{}; lb.version = NV_ENC_LOCK_BITSTREAM_VER; lb.outputBitstream = bs[j.i];
            if (!nv.nvEncLockBitstream(enc, &lb)) {
                au.clear();
                nals((uint8_t*)lb.bitstreamBufferPtr, lb.bitstreamSizeInBytes, [&](const uint8_t* p, size_t n) {
                    int t = p[0] & 31; if (t == 7 || t == 8 || t == 9) return;
                    uint8_t h[4] = {(uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n}; au.insert(au.end(), h, h + 4); au.insert(au.end(), p, p + n); });
                bool key = lb.pictureType == NV_ENC_PIC_TYPE_IDR;
                nv.nvEncUnlockBitstream(enc, bs[j.i]);
                store(vq, au.data(), (uint32_t)au.size(), j.pts, key, true);
            }
            { std::lock_guard<std::mutex> l(qm); busy[j.i] = false; inUse[j.src]--; } qcv.notify_all();
        }
    }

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
    static const int MIX = RATE * 4;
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
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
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
        while (!quit) {
            Sleep(40);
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
            uint64_t cap = (uint64_t)(cfg.replaySec + 4) * (cfg.mbps * 1100000ull + 200000) / 8 + (32u << 20);
            if (!ring.open(cap)) { ring.cap = 0; fail(L"Não foi possível criar o buffer de replay no disco."); return false; }
        }
        setAudio(cfg); t0 = now100(); up = true;
        tOut = std::thread([this] { output(); }); tCap = std::thread([this] { capture(); }); tAud = std::thread([this] { audio(); });
        logf("motor ligado: %dx%d @%d, %d Mbps, replay %d s", W, H, cfg.fps, cfg.mbps, cfg.replayOn ? cfg.replaySec : 0);
        return true;
    }
    bool findOutputSize() {
        Com<IDXGIAdapter1> a; if (!findOutput(a)) return false;
        DXGI_OUTPUT_DESC d; out->GetDesc(&d); W = (d.DesktopCoordinates.right - d.DesktopCoordinates.left) & ~1; H = (d.DesktopCoordinates.bottom - d.DesktopCoordinates.top) & ~1;
        out.reset(); return W > 0 && H > 0;
    }
    void stop() {
        stopRecord();
        { std::lock_guard<std::mutex> l(jobsM); for (auto& j : jobs) if (j.joinable()) j.join(); jobs.clear(); }   // termina clipes em andamento
        quit = true; qcv.notify_all();
        if (tCap.joinable()) tCap.join();
        if (tOut.joinable()) tOut.join();
        if (tAud.joinable()) tAud.join();
        closeEncoder(); ring.close(); if (up) logf("motor desligado (%llu quadros, %llu atrasados)", (unsigned long long)frames, (unsigned long long)late);
        up = false; MFShutdown();
    }
    void setAudio(const Config& c) { sysGain = c.sysVol / 100.f; micGain = c.micVol / 100.f; sys = c.sysAudio; mic = c.mic; }
    int64_t rel() { return now100() - t0; }
    void waitAudio(int64_t t) { for (int i = 0; i < 50 && audioPts < t && !quit; i++) Sleep(20); }

    bool saveClip(const std::wstring& path) {
        if (!up || !ring.cap) return false;
        int64_t end = rel();
        { std::lock_guard<std::mutex> l(rm); if (vq.empty()) return false; }
        std::lock_guard<std::mutex> l(jobsM);
        jobs.emplace_back([this, path, end] {
            waitAudio(end);
            std::vector<Pkt> v, a; int64_t from = end - cfg.replaySec * 10000000LL;
            { std::lock_guard<std::mutex> l(rm);
              size_t k = 0; bool any = false;                // ultimo quadro-chave antes do inicio pedido (ou o primeiro que houver)
              for (size_t i = 0; i < vq.size(); i++) if (vq[i].key && (!any || vq[i].pts <= from)) { k = i; any = true; }
              if (any) for (size_t i = k; i < vq.size() && vq[i].pts <= end; i++) v.push_back(vq[i]);
              if (!v.empty()) for (auto& p : aq) if (p.pts >= v[0].pts - 106666 && p.pts <= end) a.push_back(p); }
            bool ok = !v.empty(); Mp4Writer w; std::vector<uint8_t> b;
            if (ok) ok = w.open(path, W, H, cfg.fps, sps, pps, false);
            bool opened = ok; size_t ai = 0; int64_t base = ok ? v[0].pts : 0;
            auto rd = [&](const Pkt& p) { b.resize(p.size); std::lock_guard<std::mutex> l(rm); return p.off + ring.cap >= ring.head && ring.io(p.off, b.data(), p.size, false); };
            for (size_t i = 0; ok && i < v.size(); i++) {
                while (ok && ai < a.size() && a[ai].pts <= v[i].pts) { if ((ok = rd(a[ai]))) w.audio(b.data(), b.size()); ai++; }
                if (ok && (ok = rd(v[i]))) w.video(b.data(), b.size(), v[i].pts - base, v[i].key);
            }
            while (ok && ai < a.size()) { if ((ok = rd(a[ai]))) w.audio(b.data(), b.size()); ai++; }
            if (opened) ok = w.close() && ok;
            if (!ok && opened) DeleteFileW(path.c_str());
            logf("clipe %s: %ls", ok ? "salvo" : "FALHOU", path.c_str());
            if (ev.clipSaved) ev.clipSaved(ok, path);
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
        int64_t end = rel(); { std::lock_guard<std::mutex> l(rm); r->stopAt = end; } waitAudio(end);
        { std::lock_guard<std::mutex> l(rm); rec.reset(); }
        { std::lock_guard<std::mutex> l(r->m); r->closing = true; } r->cv.notify_all(); r->th.join();
        bool ok = r->mp4.close() && r->base >= 0; if (r->overflow) logf("gravacao: disco lento, houve cortes");
        logf("gravacao %s: %ls", ok ? "salva" : "FALHOU", r->path.c_str());
        if (ev.recordStopped) ev.recordStopped(ok, r->path);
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
EngineStats engineStats() {
    EngineStats s; std::unique_lock<std::recursive_mutex> l(gm, std::try_to_lock); if (!l || !g || !g->up) return s;
    std::lock_guard<std::mutex> k(g->rm); s.running = true; s.width = g->W; s.height = g->H; s.frames = g->frames; s.late = g->late;
    if (!g->vq.empty()) { s.bufferedSec = std::min<double>(g->cfg.replaySec, (g->vq.back().pts - g->vq.front().pts) / 1e7); s.bufferMB = std::min(g->ring.head, g->ring.cap) / 1048576.0; }
    if (g->rec) { s.recording = true; s.recordSec = (g->rel() - g->recStart) / 1e7; }
    return s;
}
std::vector<MonitorInfo> listMonitors() {
    std::vector<MonitorInfo> v; Com<IDXGIFactory1> f; CreateDXGIFactory1(__uuidof(IDXGIFactory1), f.vput()); Com<IDXGIAdapter1> a; Com<IDXGIOutput> o;
    for (int i = 0; f && f->EnumAdapters1(i, a.put()) == S_OK; i++) for (int j = 0; a->EnumOutputs(j, o.put()) == S_OK; j++) {
        DXGI_OUTPUT_DESC d; o->GetDesc(&d); v.push_back({d.DeviceName, int(d.DesktopCoordinates.right - d.DesktopCoordinates.left), int(d.DesktopCoordinates.bottom - d.DesktopCoordinates.top)}); }
    return v;
}
