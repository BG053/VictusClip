#include "grab.h"
#include <d3d11_4.h>
#include <dxgi.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
using namespace ABI::Windows::Graphics::Capture;
using namespace ABI::Windows::Graphics::DirectX::Direct3D11;
using ABI::Windows::Foundation::IClosable;
using ABI::Windows::Foundation::ITypedEventHandler;
using ABI::Windows::Graphics::SizeInt32;

namespace {
// Partes da API que os cabecalhos do MinGW ainda nao trazem.
template <class T> struct Prop : IInspectable { virtual HRESULT STDMETHODCALLTYPE get(T*) = 0; virtual HRESULT STDMETHODCALLTYPE put(T) = 0; };
struct Access : IInspectable { virtual HRESULT STDMETHODCALLTYPE RequestAccessAsync(int kind, IInspectable** op) = 0; };
struct AsyncInfo : IInspectable { virtual HRESULT STDMETHODCALLTYPE get_Id(UINT32*) = 0; virtual HRESULT STDMETHODCALLTYPE get_Status(int*) = 0; };
struct Dxgi : IUnknown { virtual HRESULT STDMETHODCALLTYPE GetInterface(REFIID, void**) = 0; };
const GUID kInterval = {0x67C0EA62, 0x1F85, 0x5061, {0x92, 0x5A, 0x23, 0x9B, 0xE0, 0xAC, 0x09, 0xCB}}, kBorder = {0xF2CDD966, 0x22AE, 0x5EA1, {0x95, 0x96, 0x3A, 0x28, 0x93, 0x44, 0xC3, 0xBE}},
    kAccess = {0x743ED370, 0x06EC, 0x5040, {0xA5, 0x8A, 0x90, 0x1F, 0x0F, 0x75, 0x70, 0x95}}, kAsync = {0x00000036, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}}, kDxgi = {0xA9B3D012, 0x3DF2, 0x4EE3, {0xB8, 0xD1, 0x86, 0x95, 0xF4, 0x57, 0xD3, 0xC1}},
    kAgile = {0x94EA2B94, 0xE9CC, 0x49E0, {0xC0, 0xFF, 0xEE, 0x64, 0xCA, 0x8F, 0x5B, 0x90}};
const auto BGRA = ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized;

template <class T> HRESULT factory(const wchar_t* name, REFIID id, Com<T>& t) { HSTRING h; HRESULT r = WindowsCreateString(name, (UINT32)wcslen(name), &h); if (SUCCEEDED(r)) { r = RoGetActivationFactory(h, id, t.vput()); WindowsDeleteString(h); } return r; }
template <class T> void shut(Com<T>& c) { Com<IClosable> k; if (c && SUCCEEDED(c->QueryInterface(__uuidof(IClosable), k.vput()))) k->Close(); c.reset(); }

// Avisos do Windows, vindos de outra thread: so' marcam e acordam quem espera. Cada um e' dono do proprio evento.
template <class S, class I> struct Bell : ITypedEventHandler<S*, IInspectable*> {
    std::atomic<ULONG> refs{1}; std::atomic<bool> rang{false}; HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    virtual ~Bell() { CloseHandle(ev); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** o) override { typedef ITypedEventHandler<S*, IInspectable*> H; if (id == __uuidof(IUnknown) || id == __uuidof(H) || id == kAgile) { *o = this; AddRef(); return S_OK; } *o = nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG n = --refs; if (!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE Invoke(I*, IInspectable*) override { rang = true; SetEvent(ev); return S_OK; }
};
typedef Bell<Direct3D11CaptureFramePool, IDirect3D11CaptureFramePool> FrameBell; typedef Bell<GraphicsCaptureItem, IGraphicsCaptureItem> LostBell;
}

struct ScreenGrab::Impl {
    Com<IGraphicsCaptureItem> item; Com<LostBell> lost; EventRegistrationToken t2{}; HMONITOR mon = nullptr; int fails = 0;   // o item fica de uma abertura para a outra: o Windows deixa uma porta aberta a cada um que se cria
    Com<IDirect3DDevice> dev; Com<IDirect3D11CaptureFramePool> pool; Com<IGraphicsCaptureSession> ses; Com<IDirect3D11CaptureFrame> cur; Com<FrameBell> bell; EventRegistrationToken t1{}; SizeInt32 size{};
    ~Impl() { stop(); forget(); }
    void stop() { shut(cur); if (pool && t1.value) pool->remove_FrameArrived(t1); t1.value = 0; shut(ses); shut(pool); dev.reset(); bell.reset(); }
    void forget() { if (item && t2.value) item->remove_Closed(t2); t2.value = 0; item.reset(); lost.reset(); }
    int open(ID3D11Device* d3d, HMONITOR m, int fps) {
        HRESULT r; if (m != mon || (lost && lost->rang)) forget(); mon = m; Com<IGraphicsCaptureItemInterop> it; Com<IDirect3D11CaptureFramePoolStatics2> ps; Com<Access> ac;
        if (FAILED(factory(L"Windows.Graphics.Capture.GraphicsCaptureItem", __uuidof(IGraphicsCaptureItemInterop), it)) || FAILED(factory(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool", __uuidof(IDirect3D11CaptureFramePoolStatics2), ps))
            || FAILED(factory(L"Windows.Graphics.Capture.GraphicsCaptureAccess", kAccess, ac))) return -1;
        auto wrap = (HRESULT(WINAPI*)(IDXGIDevice*, IInspectable**))(void*)GetProcAddress(GetModuleHandleW(L"d3d11.dll"), "CreateDirect3D11DeviceFromDXGIDevice"); if (!wrap) return -1;
        Com<ID3D11Multithread> mt; if (SUCCEEDED(d3d->QueryInterface(__uuidof(ID3D11Multithread), mt.vput()))) mt->SetMultithreadProtected(TRUE);   // o Windows usa o mesmo device em outra thread
        Com<IDXGIDevice> dx; Com<IInspectable> in; if (FAILED(r = d3d->QueryInterface(__uuidof(IDXGIDevice), dx.vput())) || FAILED(r = wrap(dx, in.put())) || FAILED(r = in->QueryInterface(__uuidof(IDirect3DDevice), dev.vput()))) return no("dispositivo", r);
        if (!item) { *lost.put() = new LostBell; if (FAILED(r = it->CreateForMonitor(mon, __uuidof(IGraphicsCaptureItem), item.vput())) || FAILED(r = item->add_Closed(lost, &t2))) { forget(); return no("monitor", r); } }
        if (FAILED(r = item->get_Size(&size))) return no("tamanho", r);
        if (FAILED(r = ps->CreateFreeThreaded(dev, BGRA, 2, size, pool.put())) || FAILED(r = pool->CreateCaptureSession(item, ses.put()))) return no("sessao", r);
        // Sem o limite, o Windows copiaria a tela a cada quadro do jogo; sem poder tirar a borda, ele desenharia uma moldura amarela.
        Com<Prop<INT64>> iv; Com<Prop<boolean>> bd; if (FAILED(ses->QueryInterface(kInterval, iv.vput())) || FAILED(ses->QueryInterface(kBorder, bd.vput()))) return -1;
        static bool asked; Com<IInspectable> op; Com<AsyncInfo> ai; int st = 0; if (!asked && (asked = true) && SUCCEEDED(ac->RequestAccessAsync(0, op.put())) && op && SUCCEEDED(op->QueryInterface(kAsync, ai.vput()))) for (int i = 0; i < 100 && SUCCEEDED(ai->get_Status(&st)) && !st; i++) Sleep(10);
        boolean b = 1; bd->put(0); if (FAILED(bd->get(&b)) || b) return -1;
        if (FAILED(r = iv->put(6300000 / fps))) return no("ritmo", r);   // o Windows so' entrega nos tiques do monitor: pedir o tempo exato faz pular um sim, um nao (37 em vez de 60). Com 63% dele, todo tique ou um a cada dois passa, sempre no mesmo passo
        *bell.put() = new FrameBell; if (FAILED(r = pool->add_FrameArrived(bell, &t1)) || FAILED(r = ses->StartCapture())) return no("inicio", r);
        if (WaitForSingleObject(bell->ev, 1500)) return no("primeira imagem", E_PENDING);   // a primeira vem sempre, mesmo com a tela parada
        SetEvent(bell->ev); fails = 0; return 1;
    }
    int no(const char* what, HRESULT r) { static HRESULT last; if (r != last) logf("captura nova, %s: %08lx", what, (unsigned long)r); last = r; if (++fails % 4 == 0) forget(); return 0; }
};
int ScreenGrab::open(ID3D11Device* dev, HMONITOR mon, int fps) { close(); if (!p) p = new Impl; int r = p->open(dev, mon, fps); if (r < 1) p->stop(); on = r > 0; return r; }
void ScreenGrab::close() { if (p) p->stop(); on = false; }
void ScreenGrab::free() { delete p; p = nullptr; on = false; }
void ScreenGrab::wait(int64_t t, HANDLE quit) { HANDLE h[2] = {quit, p->bell->ev}; WaitForMultipleObjects(2, h, FALSE, t > 0 ? (DWORD)((t + 9999) / 10000) : 0); }
void ScreenGrab::done() { shut(p->cur); }
int ScreenGrab::next(Com<ID3D11Texture2D>& tex, int64_t& when, int& skipped) {
    if (p->lost->rang) return -1;
    done(); Com<IDirect3D11CaptureFrame> f; skipped = 0;
    while (SUCCEEDED(p->pool->TryGetNextFrame(f.put())) && f) { if (p->cur) { skipped++; done(); } p->cur = f; }
    if (!p->cur) return 0;
    SizeInt32 s; ABI::Windows::Foundation::TimeSpan at{}; if (FAILED(p->cur->get_ContentSize(&s))) return -1;
    if (s.Width != p->size.Width || s.Height != p->size.Height) { done(); p->size = s; return s.Width > 0 && s.Height > 0 && SUCCEEDED(p->pool->Recreate(p->dev, BGRA, 2, s)) ? 0 : -1; }   // a tela mudou de resolucao: a proxima imagem ja' vem no tamanho novo
    p->cur->get_SystemRelativeTime(&at); int64_t n = now100(); when = at.Duration; if (when > n || when < n - 2000000) when = n;
    Com<IDirect3DSurface> sf; Com<Dxgi> dx; return SUCCEEDED(p->cur->get_Surface(sf.put())) && SUCCEEDED(sf->QueryInterface(kDxgi, dx.vput())) && SUCCEEDED(dx->GetInterface(__uuidof(ID3D11Texture2D), tex.vput())) ? 1 : -1;
}
