// VictusClip: bandeja, atalhos, painel, avisos.
#include "common.h"
#include "engine.h"
#include "stats.h"
#include <algorithm>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <math.h>
#include <windowsx.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <stdarg.h>
#include <time.h>
#include <locale.h>
#include <functional>
#include <wincrypt.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-pragmas"
#include "../third_party/webview2/WebView2.h"
#pragma clang diagnostic pop
using namespace Gdiplus;

Config g_cfg;
static const bool g_teste = wcsstr(GetCommandLineW(), L"--teste") != nullptr;         // segunda instancia isolada, para testar sem mexer na que esta' em uso
static const bool g_visible = g_teste && wcsstr(GetCommandLineW(), L"--visivel");
static const wchar_t *kClass = g_teste ? L"VictusClipTeste" : L"VictusClipMain", *kPanel = g_teste ? L"VictusClipTestePainel" : L"VictusClipPanel", *kRun = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
enum { WM_TRAY = WM_APP + 1, WM_CLIP, WM_RECDONE, WM_FAIL, WM_WARN, WM_CMD, WM_REFRESH, WM_DRVDONE, WM_STATS, WM_THUMBS, WM_AWAY, WM_WEB, WM_SLID, WM_TOASTPIC, WM_TOASTEND };
enum { CMD_SAVE = 1, CMD_REC, CMD_REPLAY, CMD_PANEL, CMD_MIC, CMD_QUIT, CMD_FOLDER, CMD_OSD };
enum { T_UI = 1, T_RETRY, T_COLOR, T_HOTKEY, T_DRIVER, T_HEALTH, T_SAVE, T_IND, T_EXCL, T_SLIDE };

// ---------- utilidades ----------
std::wstring fmtw(const wchar_t* f, ...) { wchar_t b[4096]; va_list a; va_start(a, f); _vsnwprintf(b, 4095, f, a); b[4095] = 0; va_end(a); return b; }
std::wstring appDataDir() {
    static std::wstring d = [] { PWSTR p = nullptr; SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p); std::wstring s = std::wstring(p) + (g_teste ? L"\\VictusClip-teste" : L"\\VictusClip"); CoTaskMemFree(p); CreateDirectoryW(s.c_str(), nullptr); return s; }();
    return d;
}
void logf(const char* f, ...) {
    static std::mutex m; std::lock_guard<std::mutex> l(m); std::wstring p = appDataDir() + L"\\log.txt";
    WIN32_FILE_ATTRIBUTE_DATA a; if (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) && a.nFileSizeLow > 256 * 1024) MoveFileExW(p.c_str(), (p + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
    FILE* o = _wfopen(p.c_str(), L"ab"); if (!o) return; SYSTEMTIME t; GetLocalTime(&t); fprintf(o, "%04d-%02d-%02d %02d:%02d:%02d  ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    char b[2048]; va_list v; va_start(v, f); vsnprintf(b, sizeof b, f, v); va_end(v); fprintf(o, "%s\r\n", b); fclose(o);
}
struct Field { const wchar_t* k; int* v; int lo, hi; };
static std::vector<Field> fields(Config& c) {
    return {{L"replay", &c.replayOn, 0, 1}, {L"segundos", &c.replaySec, 15, 1200}, {L"mbps", &c.mbps, 4, 100}, {L"fps", &c.fps, 30, 144}, {L"somSistema", &c.sysAudio, 0, 1}, {L"microfone", &c.mic, 0, 1}, {L"volumeSistema", &c.sysVol, 0, 200}, {L"volumeMicrofone", &c.micVol, 0, 200},
            {L"tela", &c.monitor, 0, 15}, {L"saturacao", &c.saturation, 0, 200}, {L"driverStudio", &c.driverStudio, 0, 1}, {L"driverLimpo", &c.driverClean, 0, 1}, {L"driverSomente", &c.driverOnly, 0, 1}, {L"driverAviso", &c.driverCheck, 0, 1}, {L"indicador", &c.indicator, 0, 1}, {L"indicadorCanto", &c.indPos, 0, 3},
            {L"tecla0", &c.hk[0], 0, 0xFFFFFFF}, {L"tecla1", &c.hk[1], 0, 0xFFFFFFF}, {L"tecla2", &c.hk[2], 0, 0xFFFFFFF}, {L"tecla3", &c.hk[3], 0, 0xFFFFFFF}, {L"tecla4", &c.hk[4], 0, 0xFFFFFFF}, {L"tecla5", &c.hk[5], 0, 0xFFFFFFF},
            {L"osd", &c.osd, 0, 1}, {L"osdPosicao", &c.osdPos, 0, 5}, {L"osdDetalhe", &c.osdLevel, 0, 2}, {L"osdGrafico", &c.osdGraph, 0, 1}, {L"osdNucleos", &c.osdCores, 0, 1}, {L"osdTamanho", &c.osdScale, 70, 200}, {L"osdContraste", &c.osdContrast, 0, 100}, {L"osdFundo", &c.osdAlpha, 0, 100}, {L"osdNosClipes", &c.osdClip, 0, 1}};
}
static std::wstring iniPath() { return appDataDir() + L"\\config.ini"; }
void Config::load() {
    const int def[6] = {MAKELONG(VK_F10, MOD_CONTROL | MOD_ALT), MAKELONG(VK_F9, MOD_ALT), MAKELONG(VK_F10, MOD_ALT | MOD_SHIFT), MAKELONG('Z', MOD_ALT), MAKELONG('M', MOD_CONTROL | MOD_ALT), MAKELONG('R', MOD_ALT)};
    for (int i = 0; i < 6; i++) hk[i] = def[i];
    for (auto& f : fields(*this)) *f.v = std::max(f.lo, std::min(f.hi, (int)GetPrivateProfileIntW(L"VictusClip", f.k, *f.v, iniPath().c_str())));
    wchar_t b[MAX_PATH]; GetPrivateProfileStringW(L"VictusClip", L"pasta", L"", b, MAX_PATH, iniPath().c_str()); folder = b;
    if (folder.empty()) { PWSTR p = nullptr; SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &p); folder = std::wstring(p ? p : L"C:") + L"\\VictusClip"; CoTaskMemFree(p); }
}
void Config::save() {
    if (GetFileAttributesW(iniPath().c_str()) == INVALID_FILE_ATTRIBUTES) { FILE* f = _wfopen(iniPath().c_str(), L"wb"); if (f) { fwrite("\xFF\xFE", 1, 2, f); fclose(f); } }   // UTF-16: aceita acentos na pasta
    for (auto& f : fields(*this)) WritePrivateProfileStringW(L"VictusClip", f.k, std::to_wstring(*f.v).c_str(), iniPath().c_str());
    WritePrivateProfileStringW(L"VictusClip", L"pasta", folder.c_str(), iniPath().c_str());
}
static std::wstring exePath() { wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH); return p; }
static bool autostart() { return RegGetValueW(HKEY_CURRENT_USER, kRun, L"VictusClip", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == 0; }
static void setAutostart(bool on) {
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, kRun, 0, KEY_SET_VALUE, &k)) return; std::wstring v = L"\"" + exePath() + L"\" --tray";
    if (on) RegSetValueExW(k, L"VictusClip", 0, REG_SZ, (BYTE*)v.c_str(), (DWORD)(v.size() + 1) * 2); else RegDeleteValueW(k, L"VictusClip"); RegCloseKey(k);
}
static std::wstring dur(int s) { return s < 60 ? fmtw(L"%d s", s) : s % 60 ? fmtw(L"%d min %d s", s / 60, s % 60) : fmtw(L"%d min", s / 60); }

static HWND g_lastFg;                                       // ultima janela em foco que nao e' do VictusClip
static bool looksLikeGame(HWND w, const wchar_t* exe) {      // cobre a tela inteira ou vem de uma loja de jogos
    std::wstring p = exe; for (auto& ch : p) ch = towlower(ch); for (auto* s : {L"\\steamapps\\common\\", L"\\epic games\\", L"\\riot games\\", L"\\ubisoft game launcher\\games\\", L"\\ea games\\", L"\\gog galaxy\\games\\", L"\\xboxgames\\", L"\\battle.net\\", L"\\roblox\\", L"\\.minecraft\\"}) if (p.find(s) != std::wstring::npos) return true;
    RECT r; MONITORINFO m{}; m.cbSize = sizeof m; if (IsIconic(w) || !GetWindowRect(w, &r) || !GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &m)) return false;
    return !(GetWindowLongW(w, GWL_STYLE) & WS_CAPTION & ~WS_BORDER) && r.left <= m.rcMonitor.left && r.top <= m.rcMonitor.top && r.right >= m.rcMonitor.right && r.bottom >= m.rcMonitor.bottom;
}
static std::wstring foregroundApp() {                        // nome da pasta do clipe: o jogo em foco; fora de jogo, Area de Trabalho
    HWND w = GetForegroundWindow(); wchar_t c[64] = {}; if (w) GetClassNameW(w, c, 64); if (w && !wcsncmp(c, L"VictusClip", 10) && IsWindow(g_lastFg)) { w = g_lastFg; GetClassNameW(w, c, 64); }
    if (!w || !wcscmp(c, L"Progman") || !wcscmp(c, L"WorkerW") || !wcscmp(c, L"Shell_TrayWnd") || !wcsncmp(c, L"VictusClip", 10)) return L"Área de Trabalho";
    DWORD pid = 0; GetWindowThreadProcessId(w, &pid); HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid); wchar_t p[MAX_PATH] = {}; DWORD n = MAX_PATH;
    if (h) { QueryFullProcessImageNameW(h, 0, p, &n); CloseHandle(h); }
    if (!*p || !looksLikeGame(w, p)) return L"Área de Trabalho";
    std::wstring r; DWORD z, len = *p ? GetFileVersionInfoSizeW(p, &z) : 0;
    if (len) { std::vector<BYTE> b(len); struct { WORD l, c; }* t; UINT k; wchar_t* s;
        if (GetFileVersionInfoW(p, 0, len, b.data()) && VerQueryValueW(b.data(), L"\\VarFileInfo\\Translation", (void**)&t, &k) && k >= 4 && VerQueryValueW(b.data(), fmtw(L"\\StringFileInfo\\%04x%04x\\FileDescription", t->l, t->c).c_str(), (void**)&s, &k) && k > 1) r = s; }
    if (r.empty()) { r = p; r = r.substr(r.find_last_of(L'\\') + 1); if (r.size() > 4) r.resize(r.size() - 4); }
    if (r == L"cs2") r = L"Counter-Strike 2";
    for (auto& ch : r) if (ch < 32 || wcschr(L"\\/:*?\"<>|", ch)) ch = L' ';
    if (r.size() > 60) r.resize(60);
    while (!r.empty() && (r.back() == L' ' || r.back() == L'.')) r.pop_back();
    return r.empty() ? L"Área de Trabalho" : r;
}
static std::wstring newFile(const wchar_t* kind) {
    std::wstring app = foregroundApp(), d = g_cfg.folder + L"\\" + app; SHCreateDirectoryExW(nullptr, d.c_str(), nullptr); SYSTEMTIME t; GetLocalTime(&t);
    return d + L"\\" + app + fmtw(L" %04d.%02d.%02d - %02d.%02d.%02d.%02d%s.mp4", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds / 10, kind);
}

// ---------- estado ----------
static HWND g_main, g_panel, g_toast, g_dot, g_osd; static HINSTANCE g_inst; static UINT g_taskbar; static int g_retries; static bool g_pausedForDriver, g_recWanted;
static std::wstring g_lastClip, g_status; static bool g_hkOk[6], g_fpsAsked; static int g_capture = -1;
static struct { DriverInfo latest; std::wstring installed, msg; bool checking = false, busy = false, installing = false; std::atomic<int> permille{-1}; std::atomic<bool> cancel{false}; } g_drv;
static bool g_colorOk = true;

// fila: ligar/desligar o motor leva algumas centenas de ms, nunca na thread da janela
static std::deque<std::function<void()>> g_q; static std::mutex g_qm; static std::condition_variable g_qc; static std::thread g_worker;
static void later(std::function<void()> f) { { std::lock_guard<std::mutex> l(g_qm); g_q.push_back(std::move(f)); } g_qc.notify_one(); }
static void workerMain() { for (;;) { std::function<void()> f; { std::unique_lock<std::mutex> l(g_qm); g_qc.wait(l, [] { return !g_q.empty(); }); f = std::move(g_q.front()); g_q.pop_front(); } if (!f) return; f(); } }

static void postText(UINT m, WPARAM w, const std::wstring& s) { auto* p = new std::wstring(s); if (!PostMessageW(g_main, m, w, (LPARAM)p)) delete p; }
static EngineEvents events() {
    EngineEvents e; e.clipSaved = [](bool ok, std::wstring p) { postText(WM_CLIP, ok, p); }; e.recordStopped = [](bool ok, std::wstring p) { postText(WM_RECDONE, ok, p); };
    e.failed = [](std::wstring s) { postText(WM_FAIL, 0, s); }; e.warned = [](std::wstring s) { postText(WM_WARN, 0, s); }; return e;
}
static void webState();
static void refresh() { if (!g_panel) return; InvalidateRect(g_panel, nullptr, FALSE); webState(); }
static void syncEngine() {                                   // deixa o motor no estado pedido pela configuracao
    Config c = g_cfg; bool want = (c.replayOn || g_recWanted) && !g_pausedForDriver;
    later([c, want] { if (want) engineStart(c, events()); else engineStop(); PostMessageW(g_main, WM_REFRESH, 0, 0); });
}

// ---------- desenho ----------
static Color Bg(255, 0x0B, 0x0B, 0x0C), PanelC(255, 0x26, 0x26, 0x28), Hi(255, 0x3A, 0x3A, 0x3D), Line(255, 0x3A, 0x40, 0x4B), Txt(255, 0xEC, 0xED, 0xEF), Muted(255, 0x9A, 0xA1, 0xAE), Cyan(255, 0x86, 0xCC, 0x1E), Red(255, 0xE8, 0x54, 0x3F), Amber(255, 0xE9, 0xA9, 0x3C), Good(255, 0x6C, 0xC9, 0x8E);
static void rr(GraphicsPath& p, RectF r, float k) { k = std::min(k, std::min(r.Width, r.Height) / 2); float d = k * 2; p.AddArc(r.X, r.Y, d, d, 180, 90); p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90); p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90); p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90); p.CloseFigure(); }
static void fillR(Graphics& g, RectF r, float k, Color c) { GraphicsPath p; rr(p, r, k); SolidBrush b(c); g.FillPath(&b, &p); }
static HICON makeIcon(int state, int n) {                    // 0 desligado, 1 replay, 2 gravando
    Bitmap bm(n, n, PixelFormat32bppARGB); Graphics g(&bm); g.SetSmoothingMode(SmoothingModeAntiAlias); float k = n / 32.f;
    Color c = state == 2 ? Red : state ? Cyan : Muted; fillR(g, RectF(k, k, 30 * k, 30 * k), 8 * k, Color(255, 0x1C, 0x1E, 0x26));
    Pen p(c, 3.2f * k); p.SetStartCap(LineCapRound); g.DrawArc(&p, 7 * k, 7 * k, 18 * k, 18 * k, -60, 300);
    SolidBrush b(state ? c : Muted); PointF tri[3] = {{13.5f * k, 11.5f * k}, {13.5f * k, 20.5f * k}, {20.5f * k, 16 * k}};
    if (state == 2) g.FillEllipse(&b, 12 * k, 12 * k, 8 * k, 8 * k); else g.FillPolygon(&b, tri, 3);
    HICON h = nullptr; bm.GetHICON(&h); return h;
}
static int trayState() { auto s = engineStats(); return s.recording ? 2 : s.running ? 1 : 0; }
static void tray(DWORD op, const wchar_t* title = nullptr, const wchar_t* text = nullptr) {
    static HICON old; NOTIFYICONDATAW d{}; d.cbSize = sizeof d; d.hWnd = g_main; d.uID = 1; d.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP; d.uCallbackMessage = WM_TRAY; int st = trayState();
    d.hIcon = makeIcon(st, GetSystemMetrics(SM_CXSMICON)); std::wstring t = st == 2 ? L"VictusClip: gravando" : st ? L"VictusClip: guardando os últimos " + dur(g_cfg.replaySec) : L"VictusClip: replay desligado"; wcsncpy(d.szTip, t.c_str(), 127);
    if (title) { d.uFlags |= NIF_INFO; wcsncpy(d.szInfoTitle, title, 63); wcsncpy(d.szInfo, text, 255); d.dwInfoFlags = NIIF_NONE; }
    if (op != NIM_DELETE && !Shell_NotifyIconW(op, &d) && op == NIM_MODIFY) Shell_NotifyIconW(NIM_ADD, &d);
    if (op == NIM_DELETE) Shell_NotifyIconW(op, &d); if (old) DestroyIcon(old); old = d.hIcon;
}

// ---------- avisos sobre o jogo (nao aparecem nos clipes) ----------
static void layered(HWND w, Bitmap& bm, int x, int y) {
    HDC s = GetDC(nullptr), m = CreateCompatibleDC(s); HBITMAP h; bm.GetHBITMAP(Color(0, 0, 0, 0), &h); auto o = SelectObject(m, h); SIZE z{(LONG)bm.GetWidth(), (LONG)bm.GetHeight()}; POINT p{x, y}, q{0, 0}; BLENDFUNCTION b{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(w, s, &p, &z, m, &q, 0, &b, ULW_ALPHA); SelectObject(m, o); DeleteObject(h); DeleteDC(m); ReleaseDC(nullptr, s);
}
static HWND overlay() { HWND w = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"VictusClipOverlay", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, g_inst, nullptr); if (!g_visible) SetWindowDisplayAffinity(w, WDA_EXCLUDEFROMCAPTURE); return w; }
static RECT activeMonitor() { MONITORINFO mi{}; mi.cbSize = sizeof mi; HWND f = GetForegroundWindow(); GetMonitorInfoW(MonitorFromWindow(f ? f : g_main, MONITOR_DEFAULTTOPRIMARY), &mi); return mi.rcMonitor; }
// ---- aviso em vidro ----
// Desenhado aqui, sem WebView2: aparece durante o jogo e nao pode pesar.
struct Toast { std::wstring a, b, path; Color c; int icon = 0; std::vector<uint32_t> back; int w = 0, h = 0, x = 0, y = 0; float k = 1; };
static Toast g_t; static std::mutex g_tm; static HBITMAP g_tbmp; static std::atomic<unsigned> g_tgen{0};   // g_tbmp e' trocado com g_tm preso
static const float TW = 364, TH = 80, TM = 18;               // corpo e margem da sombra
static void toastBackdrop(Toast& t) {                        // o que esta' atras do cartao, desfocado
    int n = t.w * t.h; t.back.assign(n, 0xFF202422); BITMAPINFO bi{}; bi.bmiHeader = {sizeof(BITMAPINFOHEADER), t.w, -t.h, 1, 32, BI_RGB}; void* px; HDC s = GetDC(nullptr), m = CreateCompatibleDC(s); HBITMAP b = CreateDIBSection(s, &bi, DIB_RGB_COLORS, &px, nullptr, 0);
    if (b) { auto o = SelectObject(m, b); if (BitBlt(m, 0, 0, t.w, t.h, s, t.x, t.y, SRCCOPY)) { GdiFlush(); memcpy(t.back.data(), px, n * 4); } SelectObject(m, o); DeleteObject(b); } DeleteDC(m); ReleaseDC(nullptr, s);
    int r = std::max(1, (int)(5 * t.k)); std::vector<uint32_t> tmp(n);
    for (int pass = 0; pass < 4; pass++) { bool hz = !(pass & 1); int L = hz ? t.w : t.h, C = hz ? t.h : t.w, st = hz ? 1 : t.w, cs = hz ? t.w : 1; for (int c = 0; c < C; c++) { int sr = 0, sg = 0, sb = 0; auto at = [&](int i) { return t.back[c * cs + std::max(0, std::min(L - 1, i)) * st]; }; for (int i = -r; i <= r; i++) { uint32_t p = at(i); sr += p >> 16 & 255; sg += p >> 8 & 255; sb += p & 255; }
        for (int i = 0; i < L; i++) { int d = 2 * r + 1; tmp[c * cs + i * st] = (sr / d) << 16 | (sg / d) << 8 | sb / d; uint32_t in = at(i + r + 1), ou = at(i - r); sr += (int)(in >> 16 & 255) - (int)(ou >> 16 & 255); sg += (int)(in >> 8 & 255) - (int)(ou >> 8 & 255); sb += (int)(in & 255) - (int)(ou & 255); } } t.back.swap(tmp); }
}
static HBITMAP toastDraw(const Toast& t, Bitmap* pic) {
    float k = t.k, R = 26 * k, hw = TW * k / 2, hh = TH * k / 2, cx = t.w / 2.f, cy = t.h / 2.f, rim = 15 * k; Bitmap bm(t.w, t.h, PixelFormat32bppPARGB); BitmapData d; Rect all(0, 0, t.w, t.h);
    auto sdf = [&](float x, float y) { float qx = fabsf(x) - hw + R, qy = fabsf(y) - hh + R, ax = std::max(qx, 0.f), ay = std::max(qy, 0.f); return sqrtf(ax * ax + ay * ay) + std::min(std::max(qx, qy), 0.f) - R; };
    if (bm.LockBits(&all, ImageLockModeWrite, PixelFormat32bppPARGB, &d) == Ok) {
        for (int y = 0; y < t.h; y++) { auto* o = (uint32_t*)((BYTE*)d.Scan0 + y * d.Stride); for (int x = 0; x < t.w; x++) {
            float px = x + .5f - cx, py = y + .5f - cy, s = sdf(px, py), in = std::max(0.f, std::min(1.f, .5f - s)), sh = std::max(0.f, 1 - std::max(0.f, sdf(px, py - 4 * k)) / (13 * k)); sh = sh * sh * .38f;
            float r = 0, g = 0, b = 0; if (in > 0) {
                float nx = sdf(px + 1, py) - sdf(px - 1, py), ny = sdf(px, py + 1) - sdf(px, py - 1), l = sqrtf(nx * nx + ny * ny); if (l > 0) { nx /= l; ny /= l; } float e = std::max(0.f, 1 + s / rim), bend = e * e * e * 16 * k;   // a borda puxa a imagem para dentro, como lente
                int bx = std::max(0, std::min(t.w - 1, (int)(x - nx * bend))), by = std::max(0, std::min(t.h - 1, (int)(y - ny * bend))); uint32_t p = t.back[by * t.w + bx]; float tint = .70f - .22f * e * e;
                r = (p >> 16 & 255) * (1 - tint) + 14 * tint; g = (p >> 8 & 255) * (1 - tint) + 18 * tint; b = (p & 255) * (1 - tint) + 17 * tint;
                float gx = (px + hw - 44 * k) / (120 * k), gy = py / (70 * k), glow = std::max(0.f, 1 - gx * gx - gy * gy) * .20f; r += t.c.GetR() * glow; g += t.c.GetG() * glow; b += t.c.GetB() * glow;
                float line = std::max(0.f, 1 - fabsf(s + 1.1f * k) / (1.3f * k)), lit = -(nx * .55f + ny * .83f), spec = line * (.16f + .62f * std::max(0.f, lit) + .30f * std::max(0.f, -lit)) + std::max(0.f, lit) * e * e * .10f; r += 255 * spec; g += 255 * spec; b += 255 * spec; }
            float a = in + sh * (1 - in); auto q = [&](float v) { return (uint32_t)(std::min(255.f, v) * in + .5f); }; uint32_t A = (uint32_t)(a * 255 + .5f); o[x] = A << 24 | std::min(A, q(r)) << 16 | std::min(A, q(g)) << 8 | std::min(A, q(b)); } }
        bm.UnlockBits(&d); }
    { Graphics g(&bm); g.SetSmoothingMode(SmoothingModeAntiAlias); g.SetTextRenderingHint(TextRenderingHintAntiAlias); g.SetInterpolationMode(InterpolationModeHighQualityBicubic); g.SetPixelOffsetMode(PixelOffsetModeHalf); g.TranslateTransform(TM * k, TM * k); g.ScaleTransform(k, k); float tx = 74;
      static const wchar_t* fam = [] { FontFamily f(L"Segoe Fluent Icons"); return f.IsAvailable() ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets"; }(); StringFormat mid; mid.SetAlignment(StringAlignmentCenter); mid.SetLineAlignment(StringAlignmentCenter); wchar_t ic[2] = {(wchar_t)t.icon, 0};
      if (pic) { RectF r(12, 12, 90, 56); GraphicsPath p; rr(p, r, 15); float iw = (float)pic->GetWidth(), ih = (float)pic->GetHeight(), z = std::max(r.Width / iw, r.Height / ih); TextureBrush br(pic, WrapModeClamp); br.TranslateTransform(r.X + (r.Width - iw * z) / 2, r.Y + (r.Height - ih * z) / 2); br.ScaleTransform(z, z); g.FillPath(&br, &p); Pen e(Color(90, 255, 255, 255), 1); g.DrawPath(&e, &p);
        fillR(g, RectF(82, 48, 26, 26), 13, Color(255, 14, 18, 17)); fillR(g, RectF(84, 50, 22, 22), 11, t.c); Font f(fam, 12, FontStyleRegular, UnitPixel); SolidBrush b(Bg); g.DrawString(ic, -1, &f, RectF(84, 50, 22, 23), &mid, &b); tx = 120; }
      else { fillR(g, RectF(16, 18, 44, 44), 22, Color(56, t.c.GetR(), t.c.GetG(), t.c.GetB())); Font f(fam, 20, FontStyleRegular, UnitPixel); SolidBrush b(t.c); g.DrawString(ic, -1, &f, RectF(16, 18, 44, 45), &mid, &b); }
      Font f1(L"Segoe UI Semibold", 15.5f, FontStyleRegular, UnitPixel), f2(L"Segoe UI", 13, FontStyleRegular, UnitPixel); SolidBrush w(Color(255, 250, 251, 250)), m(Color(255, 208, 214, 210)); StringFormat sf(StringFormatFlagsNoWrap); sf.SetTrimming(StringTrimmingEllipsisCharacter);
      g.DrawString(t.a.c_str(), -1, &f1, RectF(tx, 19, TW - tx - 16, 22), &sf, &w); g.DrawString(t.b.c_str(), -1, &f2, RectF(tx, 41, TW - tx - 16, 20), &sf, &m); }
    HBITMAP h = nullptr; bm.GetHBITMAP(Color(0, 0, 0, 0), &h); return h;
}
static void toastSet(HBITMAP h) { std::lock_guard<std::mutex> l(g_tm); if (g_tbmp) DeleteObject(g_tbmp); g_tbmp = h; }
static void toastRun(HWND w, int x, int y, int W, int H, float k, unsigned gen) {   // entra com leve balanco, espera e sai
    LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a); BOOL anim = TRUE; SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0); const double in = 620, hold = 3400, out = 340; HDC s = GetDC(nullptr), m = CreateCompatibleDC(s);
    while (gen == g_tgen) { QueryPerformanceCounter(&b); double t = (b.QuadPart - a.QuadPart) * 1000. / f.QuadPart, dx = 0, al = 1; bool rest = false;
        if (t < in) { double u = t / in; al = std::min(1.0, u * 2.6); dx = anim ? exp(-6.5 * u) * cos(7 * u) * 90 * (1 - u) : 0; } else if (t < hold) rest = true; else if (t < hold + out) { double u = (t - hold) / out; al = 1 - u; dx = anim ? u * u * 70 : 0; } else break;
        { std::lock_guard<std::mutex> l(g_tm); if (gen != g_tgen || !g_tbmp) break; auto o = SelectObject(m, g_tbmp); SIZE z{W, H}; POINT p{x + (int)lround(dx * k), y}, q{0, 0}; BLENDFUNCTION bf{AC_SRC_OVER, 0, (BYTE)(al * 255), AC_SRC_ALPHA}; UpdateLayeredWindow(w, s, &p, &z, m, &q, 0, &bf, ULW_ALPHA); SelectObject(m, o); }
        if (rest) Sleep(60); else if (FAILED(DwmFlush())) Sleep(7); }
    DeleteDC(m); ReleaseDC(nullptr, s); if (gen == g_tgen) PostMessageW(g_main, WM_TOASTEND, gen, 0);
}
static void toast(const std::wstring& a, const std::wstring& b, Color c, int icon = 0, const std::wstring& path = L"") {
    unsigned gen = ++g_tgen; Toast t; t.a = a; t.b = b; t.c = c; t.path = path; t.icon = icon ? icon : c.GetValue() == Amber.GetValue() || c.GetValue() == Red.GetValue() ? 0xE7BA : 0xE73E; float k = t.k = GetDpiForSystem() / 96.f; t.w = (int)((TW + 2 * TM) * k); t.h = (int)((TH + 2 * TM) * k);
    RECT r = activeMonitor(); int top = g_cfg.osd && g_cfg.osdPos == 2 ? (int)(26 * k) : 0; t.x = r.right - t.w - (int)(4 * k); t.y = r.top + top + (int)(4 * k); toastBackdrop(t); toastSet(toastDraw(t, nullptr)); g_t = t;
    if (!g_toast) g_toast = overlay(); HWND w = g_toast; ShowWindow(w, SW_SHOWNOACTIVATE); SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); std::thread(toastRun, w, t.x, t.y, t.w, t.h, k, gen).detach();
    if (!path.empty()) std::thread([gen, path] {              // a miniatura chega um instante depois e entra no cartao
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); IShellItemImageFactory* f; HBITMAP h = nullptr; if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_IShellItemImageFactory, (void**)&f))) { if (FAILED(f->GetImage({270, 168}, (SIIGBF)(SIIGBF_BIGGERSIZEOK | SIIGBF_THUMBNAILONLY), &h))) h = nullptr; f->Release(); }
        CoUninitialize(); if (h && !PostMessageW(g_main, WM_TOASTPIC, gen, (LPARAM)h)) DeleteObject(h); }).detach();
}
static std::wstring clipLine(const std::wstring& path, int sec) {   // "Counter-Strike 2 · 2 min 30 s"
    size_t e = path.find_last_of(L'\\'), s = e == std::wstring::npos || !e ? e : path.find_last_of(L'\\', e - 1); std::wstring app = s == std::wstring::npos ? L"" : path.substr(s + 1, e - s - 1); return sec > 0 ? app + L" · " + dur(sec) : app;
}
// Microfone (cima), clipe (meio) e gravacao (baixo): cada um so' aparece enquanto esta' ativo.
static void indicators() {
    auto s = engineStats(); bool on[3] = {s.running && g_cfg.mic, s.running && g_cfg.replayOn, s.recording}; int n = g_cfg.indicator ? on[0] + on[1] + on[2] : 0;
    if (!n) { if (g_dot) DestroyWindow(g_dot); g_dot = nullptr; return; }
    float k = GetDpiForSystem() / 96.f; const float Q = 24, G = 8; int W = (int)(Q * k), H = (int)((n * (Q + G) - G) * k); Bitmap bm(W, H, PixelFormat32bppPARGB);
    { Graphics g(&bm); g.SetSmoothingMode(SmoothingModeAntiAlias); g.ScaleTransform(k, k); float y = 0; SolidBrush w(Color(255, 255, 255, 255)), r(Red); Pen p(Color(255, 255, 255, 255), 1.7f);
      for (int i = 0; i < 3; i++) { if (!on[i]) continue; fillR(g, RectF(0, y, Q, Q), 5, Color(235, 0x0C, 0x0D, 0x10)); float cy = y + 12;
        if (i == 0) { fillR(g, RectF(9.8f, cy - 7, 4.4f, 8.4f), 2.2f, Color(255, 255, 255, 255)); g.DrawArc(&p, 7.6f, cy - 5.2f, 8.8f, 8.8f, 0, 180); g.DrawLine(&p, 12.f, cy + 3.6f, 12.f, cy + 6.6f); }
        else if (i == 1) { g.DrawArc(&p, 6.4f, cy - 5.6f, 11.2f, 11.2f, -75, 150); g.DrawArc(&p, 6.4f, cy - 5.6f, 11.2f, 11.2f, 105, 150); PointF a[3] = {{12.6f, cy - 8.2f}, {12.6f, cy - 3.2f}, {9.4f, cy - 5.7f}}, b[3] = {{11.4f, cy + 8.2f}, {11.4f, cy + 3.2f}, {14.6f, cy + 5.7f}}; g.FillPolygon(&w, a, 3); g.FillPolygon(&w, b, 3); g.FillEllipse(&w, 9.8f, cy - 2.2f, 4.4f, 4.4f); }
        else { g.DrawArc(&p, 6.4f, cy - 5.6f, 11.2f, 11.2f, 90, 270); g.FillEllipse(&r, 9.2f, cy - 2.8f, 5.6f, 5.6f); }
        y += Q + G; } }
    if (!g_dot) g_dot = overlay(); RECT m = activeMonitor(); int gap = (int)(10 * k), c = g_cfg.indPos; layered(g_dot, bm, c & 1 ? m.right - W - gap : m.left + gap, c & 2 ? m.bottom - H - gap : m.top + gap);
    ShowWindow(g_dot, SW_SHOWNOACTIVATE); SetWindowPos(g_dot, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}
static std::wstring g_exclusive;                              // ultimo jogo visto em tela cheia exclusiva (nenhuma janela aparece por cima dele)
static void checkExclusive() { QUERY_USER_NOTIFICATION_STATE q; if (FAILED(SHQueryUserNotificationState(&q))) return; if (q == QUNS_RUNNING_D3D_FULL_SCREEN) { std::wstring a = foregroundApp(); if (a != g_exclusive) logf("tela cheia exclusiva: %ls", a.c_str()); g_exclusive = a; } else if (!g_exclusive.empty() && q == QUNS_BUSY && foregroundApp() == g_exclusive) g_exclusive.clear(); }
static void CALLBACK onForeground(HWINEVENTHOOK, DWORD, HWND h, LONG, LONG, DWORD, DWORD) { DWORD pid = 0; GetWindowThreadProcessId(h, &pid); if (h && pid != GetCurrentProcessId()) g_lastFg = h; if (g_main) SetTimer(g_main, T_EXCL, 2500, nullptr); if (g_dot) SetTimer(g_main, T_IND, 400, nullptr); }   // jogo abriu por cima: volta para a frente

// ---------- estatisticas sobre o jogo: barra fina no padrao da Steam ----------
static Color mix(Color a, Color b, float k) { return Color(255, (BYTE)(a.GetR() + (b.GetR() - a.GetR()) * k), (BYTE)(a.GetG() + (b.GetG() - a.GetG()) * k), (BYTE)(a.GetB() + (b.GetB() - a.GetB()) * k)); }
static void osdDraw() {
    if (!g_cfg.osd || !g_osd) return; Stats s = statsGet(); int lv = g_cfg.osdLevel; float k = GetDpiForSystem() / 96.f * g_cfg.osdScale / 100.f, ct = g_cfg.osdContrast / 100.f; const float H = 23;
    auto lab = [&](Color c) { return mix(Color(255, 0xB0, 0xB0, 0xB0), c, ct); }; Color cF = lab(Color(255, 0xF0, 0x7C, 0x7C)), cC = lab(Color(255, 0xF2, 0xEE, 0x7A)), cG = lab(Color(255, 0x62, 0xD8, 0x7E)), cR = lab(Color(255, 0xA9, 0x8B, 0xF0)), val = mix(Color(255, 0xB0, 0xB0, 0xB0), Color(255, 0xF4, 0xF4, 0xF4), ct), green(255, 0x4C, 0xE0, 0x60);
    struct Item { int kind; std::wstring t, room; Color c; float gap, w; };              // kind: 0 texto, 1 unidade pequena, 2 divisoria, 3 grafico de FPS, 4 nucleos. room = largura reservada, para a barra nao tremer
    std::vector<Item> it; auto add = [&](int kd, std::wstring t, std::wstring room, Color c, float gap) { it.push_back({kd, t, room, c, gap, 0}); }; auto sep = [&] { add(2, L"", L"", val, 7); }; bool f = s.fps >= 0;
    add(0, L"FPS", L"FPS", cF, 5); add(0, f ? fmtw(L"%.0f", s.fps) : L"--", L"000", val, 5);
    if (lv == 2) { add(0, f ? fmtw(L"↓%.0f", s.fpsLow) : L"↓--", L"↓000", val, 5); add(0, f ? fmtw(L"↑%.0f", s.fpsMax) : L"↑--", L"↑000", val, 7); if (g_cfg.osdGraph) { sep(); add(3, L"", L"", green, 7); } }
    if (lv >= 1) {
        sep(); add(0, L"CPU", L"CPU", cC, 5); float top = 0; for (float v : s.cores) top = std::max(top, v);
        add(0, lv == 2 ? fmtw(L"%.0f%%/↑%.0f%%", s.cpu, top) : fmtw(L"%.0f%%", s.cpu), lv == 2 ? L"00%/↑100%" : L"100%", val, 7);
        if (lv == 2) { if (g_cfg.osdCores) add(4, L"", L"", val, 8); if (s.cpuTemp > 0) { add(0, fmtw(L"%.0f", s.cpuTemp), L"00", val, 1); add(1, L"°C", L"°C", val, 9); } if (s.cpuGHz > 0) { add(0, fmtw(L"%.2f/↑%.2f", s.cpuGHz, s.cpuGHzMax), L"0.00/↑0.00", val, 2); add(1, L"GHz", L"GHz", val, 6); } }
        sep(); add(0, L"GPU", L"GPU", cG, 5); add(0, s.gpuOk ? fmtw(L"%d%%", s.gpu) : L"--", L"100%", val, 7);
        if (lv == 2 && s.gpuOk) { add(0, fmtw(L"%d", s.gpuTemp), L"00", val, 1); add(1, L"°C", L"°C", val, 9); add(0, fmtw(L"%.1f/%.1f", s.vram, s.vramTotal), L"0.0/0.0", val, 2); add(1, L"GB", L"GB", val, 7); }
        sep(); add(0, L"RAM", L"RAM", cR, 5); add(0, fmtw(L"%.1f/%.1f", s.ram, s.ramTotal), L"00.0/00.0", val, 2); add(1, L"GB", L"GB", val, 2);
    }
    Font big(L"Segoe UI Semibold", 14, FontStyleRegular, UnitPixel), small(L"Segoe UI Semibold", 9.5f, FontStyleRegular, UnitPixel), tiny(L"Segoe UI", 8, FontStyleRegular, UnitPixel); StringFormat sf(StringFormat::GenericTypographic()); sf.SetFormatFlags(sf.GetFormatFlags() | StringFormatFlagsNoWrap); sf.SetLineAlignment(StringAlignmentCenter);
    float W = 6; { Bitmap b1(1, 1, PixelFormat32bppPARGB); Graphics g(&b1); auto wid = [&](const std::wstring& t, Font& fo) { RectF r; g.MeasureString(t.c_str(), -1, &fo, PointF(0, 0), &sf, &r); return r.Width; };
      for (auto& i : it) { i.w = i.kind == 2 ? 1 : i.kind == 3 ? 72 : i.kind == 4 ? s.cores.size() * 3.f : std::max(wid(i.t, i.kind ? small : big), wid(i.room, i.kind ? small : big)); W += i.w + i.gap; } W += 4; }
    Bitmap bm((int)ceil(W * k), (int)ceil(H * k), PixelFormat32bppPARGB);
    { Graphics g(&bm); g.SetSmoothingMode(SmoothingModeAntiAlias); g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit); g.ScaleTransform(k, k); if (g_cfg.osdAlpha) g.Clear(Color((BYTE)(g_cfg.osdAlpha * 255 / 100), 0x10, 0x10, 0x10)); float x = 6;
      auto put = [&](const std::wstring& t, Font& fo, Color c, RectF r) { if (g_cfg.osdAlpha < 60) { SolidBrush sh(Color(190, 0, 0, 0)); RectF q = r; q.Offset(1, 1); g.DrawString(t.c_str(), -1, &fo, q, &sf, &sh); } SolidBrush b(c); g.DrawString(t.c_str(), -1, &fo, r, &sf, &b); };
      for (auto& i : it) {
        if (i.kind == 0) put(i.t, big, i.c, RectF(x, 0, i.w + 20, H)); else if (i.kind == 1) put(i.t, small, i.c, RectF(x, -3, i.w + 20, H)); else if (i.kind == 2) { SolidBrush b(Color(110, 255, 255, 255)); g.FillRectangle(&b, x, 5.f, 1.f, H - 10); }
        else if (i.kind == 3) { float mx = 1; for (float v : s.fpsHist) mx = std::max(mx, v); std::vector<PointF> p; size_t n = s.fpsHist.size(); for (size_t j = 0; j < n; j++) p.push_back({x + 52 * (60 - n + j) / 59.f, H - 4 - (H - 8) * s.fpsHist[j] / mx}); if (n > 1) { Pen pen(green, 1.3f); g.DrawLines(&pen, p.data(), (int)n); } put(fmtw(L"%.0f", mx > 1 ? mx : 0), tiny, green, RectF(x + 55, 1, 20, 10)); put(L"0", tiny, green, RectF(x + 55, 12, 20, 10)); }
        else { SolidBrush b(val); for (size_t j = 0; j < s.cores.size(); j++) { float h = std::max(1.f, (H - 8) * s.cores[j] / 100); g.FillRectangle(&b, x + j * 3.f, H - 4 - h, 2.f, h); } }
        x += i.w + i.gap; } }
    RECT m = activeMonitor(); int w = bm.GetWidth(), h = bm.GetHeight(), col = g_cfg.osdPos % 3; int side = g_dot && col != 1 && g_cfg.indPos == (col ? 1 : 0) + (g_cfg.osdPos < 3 ? 0 : 2) ? (int)(42 * GetDpiForSystem() / 96.f) : 0;
    int x = col == 0 ? m.left + side : col == 1 ? (m.left + m.right - w) / 2 : m.right - w - side; layered(g_osd, bm, x, g_cfg.osdPos < 3 ? m.top : m.bottom - h);
    if (!IsWindowVisible(g_osd)) ShowWindow(g_osd, SW_SHOWNOACTIVATE); SetWindowPos(g_osd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}
static void osdSync() {
    if (!g_cfg.osd) { statsStop(); if (g_osd) DestroyWindow(g_osd); g_osd = nullptr; return; }
    if (!g_osd) g_osd = overlay(); SetWindowDisplayAffinity(g_osd, g_cfg.osdClip || g_visible ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE); statsStart([] { PostMessageW(g_main, WM_STATS, 0, 0); }); osdDraw();
}

// ---------- atalhos ----------
static const wchar_t* kHkName[6] = {L"Salvar clipe", L"Iniciar ou parar gravação", L"Ligar ou desligar replay", L"Abrir o VictusClip", L"Ligar ou desligar microfone", L"Mostrar ou esconder estatísticas"};
static std::wstring keyName(int v) {
    if (!v) return L"Sem atalho"; int m = HIWORD(v), k = LOWORD(v); std::wstring s; if (m & MOD_CONTROL) s += L"Ctrl + "; if (m & MOD_ALT) s += L"Alt + "; if (m & MOD_SHIFT) s += L"Shift + "; if (m & MOD_WIN) s += L"Win + ";
    if (k >= VK_F1 && k <= VK_F24) return s + fmtw(L"F%d", k - VK_F1 + 1); wchar_t n[64] = {}; LONG sc = MapVirtualKeyW(k, MAPVK_VK_TO_VSC) << 16; if ((k >= VK_PRIOR && k <= VK_DOWN) || k == VK_INSERT || k == VK_DELETE) sc |= 1 << 24; GetKeyNameTextW(sc, n, 64); return s + (*n ? n : L"?");
}
static void hotkeys(bool on) {                               // o que estiver ocupado (ex.: NVIDIA App aberto) e' tentado de novo a cada 10 s
    bool miss = false; for (int i = 0; i < 6; i++) { if (g_hkOk[i] && !on) { UnregisterHotKey(g_main, i + 1); g_hkOk[i] = false; } if (on && !g_hkOk[i] && g_cfg.hk[i]) { g_hkOk[i] = RegisterHotKey(g_main, i + 1, HIWORD(g_cfg.hk[i]) | MOD_NOREPEAT, LOWORD(g_cfg.hk[i])); miss |= !g_hkOk[i]; } }
    if (miss) SetTimer(g_main, T_HOTKEY, 10000, nullptr); else KillTimer(g_main, T_HOTKEY); refresh();
}

// ---------- acoes ----------
static void showPanel(bool toggle); static void closePanel(); static void dropPanel();
static void openFolder() { if (!g_lastClip.empty() && GetFileAttributesW(g_lastClip.c_str()) != INVALID_FILE_ATTRIBUTES) { ShellExecuteW(nullptr, nullptr, L"explorer.exe", (L"/select,\"" + g_lastClip + L"\"").c_str(), nullptr, SW_SHOWNORMAL); return; } SHCreateDirectoryExW(nullptr, g_cfg.folder.c_str(), nullptr); ShellExecuteW(nullptr, L"open", g_cfg.folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
static void webSend(const std::wstring& j);
static int g_clipSec, g_recSec;                              // duracao mostrada no aviso
static void saveClip() { { auto s = engineStats(); g_clipSec = (int)std::min(s.bufferedSec, (double)g_cfg.replaySec); } if (!g_cfg.replayOn) { toast(L"O replay está desligado", L"Ligue com " + keyName(g_cfg.hk[2]), Amber); return; } if (!engineSaveClip(newFile(L".Clipe"))) webSend(L"{\"clip\":false}"), toast(L"Ainda não há nada para salvar", L"Aguarde alguns segundos e tente de novo", Amber); }
static void toggleRecord() { { auto s = engineStats(); if (s.recording) g_recSec = (int)s.recordSec; }
    if (g_drv.installing) return;
    if (engineStats().recording) { g_recWanted = false; bool keep = g_cfg.replayOn; later([keep] { engineRecordStop(); if (!keep) engineStop(); PostMessageW(g_main, WM_REFRESH, 0, 0); }); return; }
    if (g_recWanted) return; g_recWanted = true; std::wstring p = newFile(L""); Config c = g_cfg;
    later([p, c] { bool ok = engineRunning() || engineStart(c, events()); ok = ok && engineRecordStart(p); postText(WM_REFRESH, ok ? 1 : 2, L""); });
}
static void toggleReplay() {
    if (engineStats().recording) { toast(L"Pare a gravação primeiro", L"O replay muda depois que ela terminar", Amber); return; }
    g_cfg.replayOn = !g_cfg.replayOn; g_cfg.save(); g_retries = 0; syncEngine(); toast(g_cfg.replayOn ? L"Replay ligado" : L"Replay desligado", g_cfg.replayOn ? L"Guardando os últimos " + dur(g_cfg.replaySec) : L"Nada está sendo guardado", g_cfg.replayOn ? Cyan : Muted, 0xE777);
}
static void setAudio() { g_cfg.save(); engineSetAudio(g_cfg); indicators(); refresh(); }
static void command(int c) {
    switch (c) { case CMD_SAVE: saveClip(); break; case CMD_REC: toggleRecord(); break; case CMD_REPLAY: toggleReplay(); break; case CMD_PANEL: showPanel(true); break; case CMD_FOLDER: openFolder(); break;
        case CMD_MIC: g_cfg.mic = !g_cfg.mic; setAudio(); toast(g_cfg.mic ? L"Microfone ligado" : L"Microfone desligado", g_cfg.mic ? L"Sua voz entra nos clipes" : L"Sua voz não é gravada", g_cfg.mic ? Cyan : Muted, g_cfg.mic ? 0xE720 : 0xF781); break;
        case CMD_OSD: g_cfg.osd = !g_cfg.osd; g_cfg.save(); osdSync(); refresh(); break;
        case CMD_QUIT: if (!g_drv.installing) DestroyWindow(g_main); break; }
}
static void checkDriver(bool manual) {
    if (g_drv.checking || g_drv.busy) return; g_drv.checking = true; g_drv.msg.clear(); refresh(); bool st = g_cfg.driverStudio;
    std::thread([manual, st] { auto* d = new DriverInfo(queryLatestDriver(st)); PostMessageW(g_main, WM_DRVDONE, manual, (LPARAM)d); }).detach();
}
static void installDriver() {
    if (g_drv.busy || !g_drv.latest.ok) return; if (engineStats().recording) { toast(L"Pare a gravação primeiro", L"A tela pisca durante a instalação do driver", Amber); return; }
    g_drv.busy = true; g_drv.cancel = false; g_drv.permille = 0; g_drv.msg.clear(); DriverInfo d = g_drv.latest; bool cl = g_cfg.driverClean, on = g_cfg.driverOnly;
    std::thread([d, cl, on] {
        std::wstring err, p = downloadDriver(d, [](double x) { g_drv.permille = (int)(x * 1000); }, g_drv.cancel, err); int rc = -1;
        if (!p.empty()) { SendMessageW(g_main, WM_DRVDONE, 10, 0); rc = runElevatedInstall(p, cl, on, err); if (rc == 0 || rc == 1) DeleteFileW(p.c_str()); if (err.empty() && rc != 0 && rc != 1) err = fmtw(L"O instalador da NVIDIA terminou com o código %d.", rc); }
        postText(WM_DRVDONE, 11 + (rc == 1), err);
    }).detach(); refresh();
}

// ---------- painel ----------
struct Thumb { std::wstring path; std::shared_ptr<Bitmap> bmp; }; static std::vector<Thumb> g_thumbs;           // quatro clipes mais recentes, so' com o painel aberto
static const int kLen[] = {30, 60, 150, 300, 600}, kRate[] = {12, 20, 35, 50, 80}, kFps[] = {30, 60, 120, 144};
struct Hit { RectF r; int id, v; };
static std::vector<Hit> g_hits; static int g_tab, g_focus = -1, g_hover = -1; static bool g_kb; static int g_drag; static float g_k = 1; static const float PW = 420, PH = 740;
enum { A_CLOSE = 1, A_TAB, A_REPLAY, A_SAVE, A_REC, A_FOLDER, A_SYS, A_MIC, A_SAT, A_SATP, A_DCHECK, A_DINST, A_DCANCEL, A_DTYPE, A_DCLEAN, A_DONLY, A_DAUTO, A_LEN, A_MBPS, A_FPS, A_MON, A_HK, A_AUTO, A_DOT, A_PICK, A_OSD, A_OPOS, A_OLEV, A_OGRAPH, A_OCORES, A_OCLIP, A_OSCALE, A_OCONT, A_OALPHA, A_OALLOW, A_IPOS, A_VSYS, A_VMIC, A_THUMB };
struct Ui {
    Graphics& g; std::vector<Hit> hits;
    void text(const std::wstring& s, RectF r, float px, Color c, bool bold = false, int al = 0, bool wrap = false) { Font f(bold ? L"Segoe UI Semibold" : L"Segoe UI", px, FontStyleRegular, UnitPixel); SolidBrush b(c); StringFormat sf(wrap ? 0 : StringFormatFlagsNoWrap); sf.SetAlignment((StringAlignment)al); sf.SetLineAlignment(wrap ? StringAlignmentNear : StringAlignmentCenter); sf.SetTrimming(StringTrimmingEllipsisCharacter); g.DrawString(s.c_str(), -1, &f, r, &sf, &b); }
    bool hot(RectF r, int id, int v = 0) { hits.push_back({r, id, v}); int i = (int)hits.size() - 1; if (g_kb && i == g_focus) { GraphicsPath p; RectF q = r; q.Inflate(3, 3); rr(p, q, 9); Pen pen(Txt, 1.5f); g.DrawPath(&pen, &p); } return i == g_hover; }
    void button(RectF r, const std::wstring& s, int id, Color bg, Color fg, bool on = true) { bool h = on && hot(r, id); Color c = h ? Color(255, std::min(255, bg.GetR() + 14), std::min(255, bg.GetG() + 14), std::min(255, bg.GetB() + 14)) : bg; fillR(g, r, 7, on ? c : PanelC); text(s, r, 13.5f, on ? fg : Muted, true, 1); }
    void slider(float y, const std::wstring& a, const std::wstring& v, float k, int id) { text(a, RectF(20, y, 250, 20), 13.5f, Txt); text(v, RectF(PW - 120, y, 100, 20), 12.5f, Muted, false, 2); bar(y + 29, k, id); }
    void icon(int c, RectF r, float px, Color col) { static const wchar_t* fam = [] { FontFamily f(L"Segoe Fluent Icons"); return f.IsAvailable() ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets"; }(); wchar_t t[2] = {(wchar_t)c, 0}; Font f(fam, px, FontStyleRegular, UnitPixel); SolidBrush b(col); StringFormat sf; sf.SetAlignment(StringAlignmentCenter); sf.SetLineAlignment(StringAlignmentCenter); g.DrawString(t, -1, &f, r, &sf, &b); }
    void line(float y) { SolidBrush b(Color(255, 0x8A, 0x8A, 0x8C)); g.FillRectangle(&b, 14.f, y, PW - 28, 1.f); }
    void row(float y, int ic, const std::wstring& a, const std::wstring& sub, int id, int v, int right, Color c = Txt, const std::wstring& state = L"") { float h = sub.empty() ? 40 : 52; RectF r(4, y, PW - 8, h); if (hot(r, id, v)) { Pen p(Txt, 2); g.DrawRectangle(&p, r); } icon(ic, RectF(14, y, 36, h), 18, c); if (sub.empty()) text(a, RectF(56, y, 260, h), 14.5f, Txt, true); else { text(a, RectF(56, y + 6, 240, 20), 14.5f, Txt, true); text(sub, RectF(56, y + 27, 310, 18), 12.5f, Muted); } if (!state.empty()) text(state, RectF(PW - 180, y, right ? 136 : 164, h), 13, c, true, 2); if (right) icon(right, RectF(PW - 44, y, 32, h), 14, Txt); }
    void keyRow(float y, int i) { RectF r(20, y, PW - 40, 28); if (hot(r, A_HK, i) || g_capture == i) fillR(g, r, 4, PanelC); text(kHkName[i], RectF(28, y, 210, 28), 13, Txt); text(g_capture == i ? L"Pressione as teclas…" : keyName(g_cfg.hk[i]) + (g_cfg.hk[i] && !g_hkOk[i] ? L" (em uso)" : L""), RectF(200, y, PW - 228, 28), 13, g_capture == i ? Cyan : g_cfg.hk[i] && !g_hkOk[i] ? Amber : Muted, false, 2); }
    void bar(float y, float k, int id) { hot(RectF(12, y - 9, PW - 24, 22), id); fillR(g, RectF(20, y, PW - 40, 5), 2.5f, Hi); float x = 20 + (PW - 40) * k; fillR(g, RectF(20, y, std::max(5.f, x - 20), 5), 2.5f, Cyan); fillR(g, RectF(x - 7, y - 4.5f, 14, 14), 7, Txt); }
    void toggle(float y, const std::wstring& a, const std::wstring& b, bool v, int id) { RectF r(20, y, PW - 40, b.empty() ? 30 : 42); hot(r, id); text(a, RectF(20, y + (b.empty() ? 5 : 2), 310, 20), 13.5f, Txt); if (!b.empty()) text(b, RectF(20, y + 21, 325, 18), 12, Muted); float ty = y + r.Height / 2 - 10; fillR(g, RectF(PW - 58, ty, 38, 20), 10, v ? Cyan : Hi); fillR(g, RectF(v ? PW - 37 : PW - 55, ty + 3, 14, 14), 7, v ? Bg : Muted); }
    void seg(float y, const std::wstring& label, const std::vector<std::wstring>& o, int sel, int id, bool on = true) { float y1 = y; if (!label.empty()) { text(label, RectF(20, y, 380, 20), 12.5f, Muted); y1 += 23; } float w = (PW - 40) / o.size(); fillR(g, RectF(20, y1, PW - 40, 32), 7, PanelC); for (size_t i = 0; i < o.size(); i++) { RectF r(20 + w * i, y1, w, 32); bool h = on && hot(r, id, (int)i); RectF q = r; q.Inflate(-3, -3); if ((int)i == sel) fillR(g, q, 5, on ? Cyan : Hi); else if (h) fillR(g, q, 5, Hi); text(o[i], r, 13, (int)i == sel ? (on ? Bg : Txt) : on ? Txt : Muted, (int)i == sel, 1); } }
};
static void findClips(const std::wstring& d, int depth, std::vector<std::pair<uint64_t, std::wstring>>& v) { WIN32_FIND_DATAW f; HANDLE h = FindFirstFileW((d + L"\\*").c_str(), &f); if (h == INVALID_HANDLE_VALUE) return; do { std::wstring n = f.cFileName; if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (depth && n[0] != L'.') findClips(d + L"\\" + n, depth - 1, v); } else if (n.size() > 4 && !_wcsicmp(n.c_str() + n.size() - 4, L".mp4")) v.push_back({((uint64_t)f.ftLastWriteTime.dwHighDateTime << 32) | f.ftLastWriteTime.dwLowDateTime, d + L"\\" + n}); } while (FindNextFileW(h, &f)); FindClose(h); }
static void loadThumbs() {                                   // miniaturas do Explorer, fora da thread da janela
    std::wstring dir = g_cfg.folder; std::thread([dir] { CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); std::vector<std::pair<uint64_t, std::wstring>> v; findClips(dir, 1, v); std::sort(v.rbegin(), v.rend()); if (v.size() > 4) v.resize(4); auto* t = new std::vector<Thumb>;
        for (auto& c : v) { Thumb x; x.path = c.second; IShellItemImageFactory* f; if (SUCCEEDED(SHCreateItemFromParsingName(c.second.c_str(), nullptr, IID_IShellItemImageFactory, (void**)&f))) { HBITMAP h; if (SUCCEEDED(f->GetImage({176, 116}, SIIGBF_BIGGERSIZEOK, &h))) { x.bmp.reset(Bitmap::FromHBITMAP(h, nullptr)); std::unique_ptr<Bitmap> own(x.bmp->Clone(0, 0, x.bmp->GetWidth(), x.bmp->GetHeight(), PixelFormat24bppRGB)); x.bmp = std::move(own); DeleteObject(h); } f->Release(); } t->push_back(x); }
        CoUninitialize(); if (!PostMessageW(g_main, WM_THUMBS, 0, (LPARAM)t)) delete t; }).detach();
}
static std::wstring driverLine() { bool known = g_drv.latest.ok, newer = known && compareVersion(g_drv.installed, g_drv.latest.version) < 0; int pm = g_drv.permille;
    return g_drv.checking ? L"Consultando a NVIDIA…" : g_drv.installing ? L"Preparando e instalando. Leva alguns minutos, a tela pode piscar. Não desligue o notebook." : g_drv.busy ? (pm >= 1000 ? L"Conferindo a assinatura da NVIDIA…" : fmtw(L"Baixando %d%% de %s", pm / 10, g_drv.latest.size.c_str())) : !g_drv.msg.empty() ? g_drv.msg : newer ? L"Há um driver novo (" + g_drv.latest.size + L")." : known ? L"Seu driver está atualizado." : L"Verifique se há um driver novo."; }
static void drawPanel(Graphics& g) {
    Ui u{g, {}}; EngineStats s = engineStats(); bool rec = s.recording; g.Clear(Bg);
    const wchar_t* names[] = {L"VICTUSCLIP", L"Tela", L"Estatísticas", L"Driver", L"Configurações", L"Repetição instantânea", L"Áudio"};
    { SolidBrush b(PanelC); g.FillRectangle(&b, 0.f, 0.f, PW, 52.f); }
    if (g_tab) { bool h = u.hot(RectF(8, 9, 36, 34), A_TAB, 0); if (h) fillR(g, RectF(8, 9, 36, 34), 4, Hi); u.icon(0xE72B, RectF(8, 9, 36, 34), 15, Txt); }
    u.text(names[g_tab], RectF(g_tab ? 52 : 22, 13, 260, 26), 17, Txt, true);
    if (!g_tab) { if (u.hot(RectF(PW - 92, 9, 38, 34), A_TAB, 4)) fillR(g, RectF(PW - 92, 9, 38, 34), 4, Hi); u.icon(0xE713, RectF(PW - 92, 9, 38, 34), 17, Txt); }
    if (u.hot(RectF(PW - 46, 9, 38, 34), A_CLOSE)) fillR(g, RectF(PW - 46, 9, 38, 34), 4, Hi); u.icon(0xE8BB, RectF(PW - 46, 9, 38, 34), 14, Txt);
    float y = 74; bool bad = false; for (int i = 0; i < 6; i++) bad |= g_cfg.hk[i] && !g_hkOk[i]; auto key = [&](int i, const wchar_t* t) { return g_cfg.hk[i] ? keyName(g_cfg.hk[i]) + L" - " + t : std::wstring(t); };
    if (g_tab == 0) {
        y = 60; u.row(y, 0xE8B9, L"Galeria", L"", A_FOLDER, 0, 0xE76C); y += 46;
        for (size_t i = 0; i < g_thumbs.size(); i++) { RectF r(22 + i * 96.f, y, 88, 58); bool h = u.hot(r, A_THUMB, (int)i); if (g_thumbs[i].bmp) g.DrawImage(g_thumbs[i].bmp.get(), r); else { SolidBrush b(PanelC); g.FillRectangle(&b, r); u.icon(0xE714, r, 18, Muted); } if (h) { Pen p(Txt, 2); g.DrawRectangle(&p, r); } }
        if (g_thumbs.empty()) u.text(L"Seus clipes aparecem aqui", RectF(22, y, 380, 58), 12.5f, Muted); y += 70; u.line(y); y += 12;
        u.row(y, 0xE7C8, rec ? fmtw(L"Gravando  %02d:%02d:%02d", (int)s.recordSec / 3600, (int)s.recordSec / 60 % 60, (int)s.recordSec % 60) : L"Gravar", key(1, rec ? L"Parar" : L"Início"), A_REC, 0, rec ? 0xE71A : 0xE768, rec ? Red : Txt); y += 58;
        u.row(y, 0xE777, L"Repetição instantânea", key(2, L"ligar/desligar"), A_TAB, 5, 0xE76C, g_cfg.replayOn ? Cyan : Txt, g_cfg.replayOn ? L"Ligada" : L"Desligada"); y += 58;
        u.row(y, 0xE74E, L"Salvar clipe", key(0, (L"salva os últimos " + dur(g_cfg.replaySec)).c_str()), A_SAVE, 0, 0xE74E); y += 66; u.line(y); y += 12;
        u.row(y, 0xE720, L"Microfone", key(4, L"ligar/desligar"), A_MIC, 0, 0, g_cfg.mic ? Cyan : Txt, g_cfg.mic ? L"Sempre ligado" : L"Desligado"); y += 58;
        u.row(y, 0xE767, L"Áudio", fmtw(L"Computador %d%%, microfone %d%%", g_cfg.sysAudio ? g_cfg.sysVol : 0, g_cfg.mic ? g_cfg.micVol : 0), A_TAB, 6, 0xE76C); y += 66; u.line(y); y += 12;
        u.row(y, 0xE9D9, L"Estatísticas", key(5, L"ligar/desligar sobreposição"), A_TAB, 2, 0xE76C, g_cfg.osd ? Cyan : Txt, g_cfg.osd ? L"Ligadas" : L""); y += 58;
        u.row(y, 0xE7F4, L"Tela", fmtw(L"Saturação em %d%%", g_cfg.saturation), A_TAB, 1, 0xE76C); y += 58;
        u.row(y, 0xE896, L"Driver", L"Versão " + g_drv.installed, A_TAB, 3, 0xE76C); y += 64;
        if (!g_status.empty()) u.text(g_status, RectF(22, y, PW - 44, 40), 12.5f, Red, false, 0, true); else if (!g_exclusive.empty() && (g_cfg.osd || g_cfg.indicator)) u.text(g_exclusive + L" está em tela cheia exclusiva, que esconde a sobreposição. Nas opções de vídeo do jogo, escolha \"Tela cheia em janela\".", RectF(22, y, PW - 44, 56), 12.5f, Amber, false, 0, true); else if (bad) u.text(L"Outro programa está usando alguns atalhos. Feche o NVIDIA App ou troque os atalhos em Configurações.", RectF(22, y, PW - 44, 40), 12.5f, Amber, false, 0, true);
    } else if (g_tab == 5) {
        u.toggle(y, L"Repetição instantânea", g_cfg.replayOn ? L"Fica guardando em segundo plano" : L"Nada está sendo guardado", g_cfg.replayOn, A_REPLAY); y += 62;
        double have = s.bufferedSec, fr = g_cfg.replayOn ? std::min(1.0, have / g_cfg.replaySec) : 0; int ticks = 38; float tw = (PW - 60) / ticks; fillR(g, RectF(20, y, PW - 40, 46), 4, PanelC);
        for (int i = 0; i < ticks; i++) fillR(g, RectF(30 + i * tw, y + 10, tw - 3, 26), 1.5f, (ticks - i) <= (int)ceil(fr * ticks) && fr > 0 ? Cyan : Hi); y += 54;
        u.text(g_cfg.replayOn ? (fr >= .995 ? L"Últimos " + dur(g_cfg.replaySec) + L" prontos" : fmtw(L"%s de %s guardados", dur((int)have).c_str(), dur(g_cfg.replaySec).c_str())) : L"Ligue para poder salvar clipes", RectF(20, y, 280, 20), 12.5f, Muted); y += 40;
        u.button(RectF(20, y, PW - 40, 46), L"Salvar clipe", A_SAVE, Cyan, Bg, g_cfg.replayOn && s.running); y += 70;
        int a = -1; for (int i = 0; i < 5; i++) if (kLen[i] == g_cfg.replaySec) a = i; u.seg(y, L"Duração do clipe", {L"30 s", L"1 min", L"2,5 min", L"5 min", L"10 min"}, a, A_LEN, !rec); y += 72;
        u.text(L"Atalhos (clique para trocar)", RectF(20, y, 380, 20), 12.5f, Muted); y += 24; u.keyRow(y, 0); u.keyRow(y + 30, 2);
    } else if (g_tab == 6) {
        u.toggle(y, L"Som do computador", L"", g_cfg.sysAudio, A_SYS); y += 34; u.slider(y, L"Volume no clipe", fmtw(L"%d%%", g_cfg.sysVol), g_cfg.sysVol / 200.f, A_VSYS); y += 72;
        u.toggle(y, L"Microfone", L"", g_cfg.mic, A_MIC); y += 34; u.slider(y, L"Volume no clipe", fmtw(L"%d%%", g_cfg.micVol), g_cfg.micVol / 200.f, A_VMIC); y += 64;
        u.text(L"100% é o volume original. Muda só o que vai para os clipes e gravações, não o que você ouve.", RectF(20, y, PW - 40, 40), 12.5f, Muted, false, 0, true);
    } else if (g_tab == 1) {
        u.text(L"Saturação", RectF(20, y, 200, 24), 15, Txt, true); u.text(fmtw(L"%d%%", g_cfg.saturation), RectF(PW - 160, y - 6, 140, 34), 26, Txt, false, 2); y += 50;
        RectF tr(20, y, PW - 40, 8); { LinearGradientBrush b(RectF(19, y, PW - 38, 8), Muted, Red, LinearGradientModeHorizontal); Color c[] = {Muted, Color(255, 0x7F, 0xA9, 0xB4), Cyan, Good, Amber, Red}; REAL p[] = {0, .3f, .5f, .7f, .85f, 1}; b.SetInterpolationColors(c, p, 6); GraphicsPath pt; rr(pt, tr, 4); g.FillPath(&b, &pt); }
        u.hot(RectF(12, y - 14, PW - 24, 36), A_SAT); float kx = 20 + (PW - 40) * g_cfg.saturation / 200.f; fillR(g, RectF(kx - 11, y - 7, 22, 22), 11, Bg); fillR(g, RectF(kx - 8, y - 4, 16, 16), 8, Txt); y += 26;
        u.text(L"Cinza", RectF(20, y, 100, 18), 12, Muted); u.text(L"Normal", RectF(PW / 2 - 50, y, 100, 18), 12, Muted, false, 1); u.text(L"Máxima", RectF(PW - 120, y, 100, 18), 12, Muted, false, 2); y += 40;
        int v = g_cfg.saturation; u.seg(y, L"", {L"Normal", L"Viva", L"Jogo", L"Intensa"}, v == 100 ? 0 : v == 120 ? 1 : v == 140 ? 2 : v == 170 ? 3 : -1, A_SATP); y += 52;
        u.text(g_colorOk ? L"O ajuste é feito no hardware de vídeo: não pesa e não altera a cor dos clipes. Ao sair do VictusClip a tela volta ao normal." : L"Nenhuma tela ligada aceitou o ajuste de saturação.", RectF(20, y, PW - 40, 60), 12.5f, g_colorOk ? Muted : Red, false, 0, true);
    } else if (g_tab == 2) {
        u.toggle(y, L"Estatísticas na tela", g_cfg.hk[5] ? keyName(g_cfg.hk[5]) + L" mostra e esconde" : L"Sem atalho", g_cfg.osd, A_OSD); y += 54;
        u.seg(y, L"Posição", {L"↖", L"↑", L"↗", L"↙", L"↓", L"↘"}, g_cfg.osdPos, A_OPOS); y += 64;
        u.seg(y, L"Nível de detalhe", {L"Só FPS", L"Resumo", L"Detalhado"}, g_cfg.osdLevel, A_OLEV); y += 68;
        if (g_cfg.osdLevel == 2) { u.toggle(y, L"Gráfico de FPS", L"", g_cfg.osdGraph, A_OGRAPH); y += 33; u.toggle(y, L"Uso do processador por núcleo", L"", g_cfg.osdCores, A_OCORES); y += 33; }
        u.toggle(y, L"Mostrar também nos clipes", L"", g_cfg.osdClip, A_OCLIP); y += 44;
        u.slider(y, L"Tamanho do texto", fmtw(L"%d%%", g_cfg.osdScale), (g_cfg.osdScale - 70) / 130.f, A_OSCALE); y += 46; u.slider(y, L"Contraste do texto", fmtw(L"%d%%", g_cfg.osdContrast), g_cfg.osdContrast / 100.f, A_OCONT); y += 46; u.slider(y, L"Opacidade do fundo", fmtw(L"%d%%", g_cfg.osdAlpha), g_cfg.osdAlpha / 100.f, A_OALPHA); y += 50;
        if (g_cfg.osd && statsGet().fpsDenied) { if (g_fpsAsked) u.text(L"Permissão concedida. Reinicie o notebook para o FPS aparecer.", RectF(20, y, PW - 40, 36), 12.5f, Good, false, 0, true); else { u.text(L"O Windows só mostra o FPS com uma permissão, dada uma única vez.", RectF(20, y, PW - 40, 18), 12.5f, Amber); u.button(RectF(20, y + 24, PW - 40, 34), L"Permitir leitura de FPS", A_OALLOW, Cyan, Bg); } }
        else u.text(L"FPS: quadros por segundo. ↓ é o 1% pior e ↑ o 1% melhor dos últimos 30 s.\nCPU: uso médio e ↑ núcleo mais carregado, temperatura, clock médio e máximo.\nGPU: uso, temperatura e memória de vídeo. RAM: usada e total.\nNão aparece em tela cheia exclusiva; use tela cheia em janela.", RectF(20, y, PW - 40, 110), 12.5f, Muted, false, 0, true);
    } else if (g_tab == 3) {
        bool known = g_drv.latest.ok, newer = known && compareVersion(g_drv.installed, g_drv.latest.version) < 0; int pm = g_drv.permille;
        u.text(L"Instalado", RectF(20, y, 180, 18), 12.5f, Muted); u.text(L"Mais recente", RectF(210, y, 190, 18), 12.5f, Muted); y += 18; u.text(g_drv.installed.empty() ? L"—" : g_drv.installed, RectF(20, y, 180, 36), 26, Txt); u.text(known ? g_drv.latest.version : L"—", RectF(210, y, 190, 36), 26, newer ? Amber : Txt); y += 42;
        std::wstring m = driverLine();
        u.text(m, RectF(20, y, PW - 40, 36), 13, newer ? Amber : Muted, false, 0, true); y += 40;
        if (g_drv.busy) { fillR(g, RectF(20, y, PW - 40, 6), 3, PanelC); if (pm > 0) fillR(g, RectF(20, y, std::max(6.f, (PW - 40) * pm / 1000.f), 6), 3, Cyan); } y += 18;
        if (g_drv.busy && !g_drv.installing) u.button(RectF(20, y, PW - 40, 44), L"Cancelar download", A_DCANCEL, Hi, Txt); else if (known) u.button(RectF(20, y, PW - 40, 44), newer ? L"Baixar e instalar " + g_drv.latest.version : L"Reinstalar " + g_drv.latest.version, A_DINST, newer ? Cyan : Hi, newer ? Bg : Txt, !g_drv.busy && !g_drv.checking); else u.button(RectF(20, y, PW - 40, 44), L"Verificar agora", A_DCHECK, Cyan, Bg, !g_drv.checking); y += 52;
        if (known) u.button(RectF(20, y, PW - 40, 34), L"Verificar de novo", A_DCHECK, PanelC, Txt, !g_drv.busy && !g_drv.checking); y += 52;
        u.toggle(y, L"Instalação limpa", L"Zera os ajustes e perfis da NVIDIA", g_cfg.driverClean, A_DCLEAN); y += 50;
        u.toggle(y, L"Só o driver", L"Não instala o NVIDIA App nem a telemetria", g_cfg.driverOnly, A_DONLY); y += 50; u.toggle(y, L"Avisar quando sair driver novo", L"Verifica uma vez por dia", g_cfg.driverCheck, A_DAUTO); y += 56; u.seg(y, L"Tipo de driver", {L"Game Ready", L"Studio"}, g_cfg.driverStudio, A_DTYPE, !g_drv.busy);
    } else {
        int a = -1, b = -1; for (int i = 0; i < 5; i++) if (kLen[i] == g_cfg.replaySec) a = i; for (int i = 0; i < 5; i++) if (kRate[i] == g_cfg.mbps) b = i; int q = -1; for (int i = 0; i < 4; i++) if (kFps[i] == g_cfg.fps) q = i;
        u.seg(y, L"Duração do clipe", {L"30 s", L"1 min", L"2,5 min", L"5 min", L"10 min"}, a, A_LEN, !rec); y += 66; u.seg(y, L"Qualidade", {L"12 Mbps", L"20", L"35", L"50", L"80"}, b, A_MBPS, !rec); y += 66;
        auto mons = listMonitors(); if (mons.size() > 1) { std::vector<std::wstring> o; for (size_t i = 0; i < mons.size() && i < 4; i++) o.push_back(fmtw(L"Tela %d", (int)i + 1)); u.seg(y, L"", o, g_cfg.monitor, A_MON, !rec); y += 40; }
        u.seg(y, L"", {L"30 fps", L"60 fps", L"120 fps", L"144 fps"}, q, A_FPS, !rec); y += 44;
        u.text(L"Atalhos (clique para trocar, Esc cancela, Delete remove)", RectF(20, y, 380, 20), 12.5f, Muted); y += 23;
        for (int i = 0; i < 6; i++) { RectF r(20, y, PW - 40, 28); if (u.hot(r, A_HK, i) || g_capture == i) fillR(g, r, 6, PanelC); u.text(kHkName[i], RectF(28, y, 210, 28), 13, Txt); u.text(g_capture == i ? L"Pressione as teclas…" : keyName(g_cfg.hk[i]) + (g_cfg.hk[i] && !g_hkOk[i] ? L" (em uso)" : L""), RectF(200, y, PW - 228, 28), 13, g_capture == i ? Cyan : g_cfg.hk[i] && !g_hkOk[i] ? Amber : Muted, false, 2); y += 29; } y += 8;
        u.toggle(y, L"Iniciar com o Windows", L"", autostart(), A_AUTO); y += 34; u.toggle(y, L"Indicadores na tela (microfone, clipe, gravação)", L"", g_cfg.indicator, A_DOT); y += 34; u.seg(y, L"", {L"↖", L"↗", L"↙", L"↘"}, g_cfg.indPos, A_IPOS, g_cfg.indicator); y += 42; u.button(RectF(20, y, PW - 40, 34), L"Pasta: " + g_cfg.folder, A_PICK, PanelC, Txt);
    }
    g_hits = u.hits;
}
static void setSat(int v) { v = std::max(0, std::min(200, v)); if (abs(v - 100) < 4) v = 100; if (v == g_cfg.saturation) return; g_cfg.saturation = v; SetTimer(g_main, T_COLOR, 30, nullptr); refresh(); }
static bool isSlider(int id) { return id == A_SAT || id == A_OSCALE || id == A_OCONT || id == A_OALPHA || id == A_VSYS || id == A_VMIC; }
static void slide(int id, float k, int step = 0) {           // k = posicao 0..1, ou step pelo teclado
    if (id == A_SAT) { setSat(step ? g_cfg.saturation + step * 5 : (int)(k * 200 + .5f)); return; }
    if (id == A_VSYS || id == A_VMIC) { int& g = id == A_VSYS ? g_cfg.sysVol : g_cfg.micVol; int n = std::max(0, std::min(200, step ? g + step * 5 : (int)(k * 200 + .5f))); if (abs(n - 100) < 4 && !step) n = 100; if (n != g) { g = n; engineSetAudio(g_cfg); refresh(); SetTimer(g_main, T_SAVE, 600, nullptr); } return; }
    int& v = id == A_OSCALE ? g_cfg.osdScale : id == A_OCONT ? g_cfg.osdContrast : g_cfg.osdAlpha; int lo = id == A_OSCALE ? 70 : 0, hi = id == A_OSCALE ? 200 : 100, n = step ? v + step * 5 : lo + (int)(k * (hi - lo) + .5f); n = std::max(lo, std::min(hi, n)); if (n != v) { v = n; osdDraw(); refresh(); SetTimer(g_main, T_SAVE, 600, nullptr); }
}
static void act(int id, int v) {
    switch (id) {
    case A_CLOSE: closePanel(); return; case A_TAB: g_tab = v; g_focus = -1; if (v == 3 && !g_drv.latest.ok) checkDriver(true); break;
    case A_REPLAY: toggleReplay(); break; case A_SAVE: saveClip(); break; case A_REC: toggleRecord(); break; case A_FOLDER: openFolder(); break;
    case A_SYS: g_cfg.sysAudio = !g_cfg.sysAudio; setAudio(); break; case A_MIC: g_cfg.mic = !g_cfg.mic; setAudio(); break;
    case A_THUMB: if (v < (int)g_thumbs.size()) ShellExecuteW(nullptr, L"open", g_thumbs[v].path.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case A_SATP: { const int p[] = {100, 120, 140, 170}; setSat(p[v]); break; }
    case A_DCHECK: g_drv.installed = installedDriver(); checkDriver(true); break; case A_DINST: installDriver(); break; case A_DCANCEL: g_drv.cancel = true; break;
    case A_DTYPE: g_cfg.driverStudio = v; g_cfg.save(); g_drv.latest = {}; checkDriver(true); break; case A_DCLEAN: g_cfg.driverClean ^= 1; g_cfg.save(); break; case A_DONLY: g_cfg.driverOnly ^= 1; g_cfg.save(); break; case A_DAUTO: g_cfg.driverCheck ^= 1; g_cfg.save(); break;
    case A_LEN: case A_MBPS: case A_FPS: case A_MON: { int& t = id == A_LEN ? g_cfg.replaySec : id == A_MBPS ? g_cfg.mbps : id == A_FPS ? g_cfg.fps : g_cfg.monitor; int n = id == A_LEN ? kLen[v] : id == A_MBPS ? kRate[v] : id == A_FPS ? kFps[v] : v; if (t != n) { t = n; g_cfg.save(); syncEngine(); } break; }
    case A_OSD: command(CMD_OSD); break; case A_OPOS: g_cfg.osdPos = v; g_cfg.save(); osdDraw(); break; case A_OLEV: g_cfg.osdLevel = v; g_cfg.save(); osdDraw(); break; case A_OGRAPH: g_cfg.osdGraph ^= 1; g_cfg.save(); osdDraw(); break; case A_OCORES: g_cfg.osdCores ^= 1; g_cfg.save(); osdDraw(); break; case A_OCLIP: g_cfg.osdClip ^= 1; g_cfg.save(); osdSync(); break;
    case A_OALLOW: later([] { if (!requestAllowFps()) g_fpsAsked = true; PostMessageW(g_main, WM_REFRESH, 0, 0); }); break;
    case A_HK: g_capture = v; hotkeys(false); break; case A_AUTO: setAutostart(!autostart()); break; case A_DOT: g_cfg.indicator ^= 1; g_cfg.save(); indicators(); break; case A_IPOS: g_cfg.indPos = v; g_cfg.save(); indicators(); osdDraw(); break;
    case A_PICK: { IFileOpenDialog* d; if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_IFileOpenDialog, (void**)&d))) break; d->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM); IShellItem* it; PWSTR p; if (SUCCEEDED(d->Show(g_panel)) && SUCCEEDED(d->GetResult(&it))) { if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { g_cfg.folder = p; CoTaskMemFree(p); g_cfg.save(); } it->Release(); } d->Release(); break; }
    } refresh();
}
// ---- painel em Liquid Glass (WebView2) ----
// So' existe com o painel aberto. Sem WebView2 no PC, drawPanel() acima assume.
static bool g_slideIn; static ICoreWebView2Controller* g_wc; static ICoreWebView2* g_web; static bool g_webTry, g_webOff, g_webReady; static unsigned g_webGen;
static const char* const kActName[] = {"", "CLOSE", "TAB", "REPLAY", "SAVE", "REC", "FOLDER", "SYS", "MIC", "SAT", "SATP", "DCHECK", "DINST", "DCANCEL", "DTYPE", "DCLEAN", "DONLY", "DAUTO", "LEN", "MBPS", "FPS", "MON", "HK", "AUTO", "DOT", "PICK", "OSD", "OPOS", "OLEV", "OGRAPH", "OCORES", "OCLIP", "OSCALE", "OCONT", "OALPHA", "OALLOW", "IPOS", "VSYS", "VMIC", "THUMB"};
static_assert(sizeof kActName / sizeof *kActName == A_THUMB + 1, "nomes das acoes fora de ordem");
template <class I, class... A> struct Handler : I {           // COM minimo para os avisos do WebView2
    std::function<HRESULT(A...)> f; IID id; std::atomic<ULONG> n{1};
    Handler(const IID& i, std::function<HRESULT(A...)> g) : f(std::move(g)), id(i) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID r, void** o) override { if (r == IID_IUnknown || r == id) { *o = this; AddRef(); return S_OK; } *o = nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++n; } ULONG STDMETHODCALLTYPE Release() override { ULONG k = --n; if (!k) delete this; return k; }
    HRESULT STDMETHODCALLTYPE Invoke(A... a) override { return f(a...); }
    virtual ~Handler() {}
};
static const IID kEnvDone = {0x4e8a3389, 0xc9d8, 0x4bd2, {0xb6, 0xb5, 0x12, 0x4f, 0xee, 0x6c, 0xc1, 0x4d}}, kCtlDone = {0x6c4819f3, 0xc9b7, 0x4260, {0x81, 0x27, 0xc9, 0xf5, 0xbd, 0xe7, 0xf6, 0x8c}}, kMsg = {0x57213f19, 0x00e6, 0x49fa, {0x8e, 0x07, 0x89, 0x8e, 0xa0, 0x1e, 0xcb, 0xd2}}, kFail = {0x79e0aea4, 0x990b, 0x42d9, {0xaa, 0x1d, 0x0f, 0xcc, 0x2e, 0x5b, 0xc7, 0xf1}};
static std::wstring js(const std::wstring& s) { std::wstring o = L"\""; for (wchar_t c : s) { if (c == L'"' || c == L'\\') { o += L'\\'; o += c; } else if (c < 32) o += fmtw(L"\\u%04x", c); else o += c; } return o + L"\""; }
static void webSend(const std::wstring& j) { if (g_web && g_webReady) g_web->PostWebMessageAsJson(j.c_str()); }
static void webState() {
    if (!g_web || !g_webReady) return; auto s = engineStats(); auto& c = g_cfg; int len = -1, rate = -1; for (int i = 0; i < 5; i++) if (kLen[i] == c.replaySec) len = i; for (int i = 0; i < 5; i++) if (kRate[i] == c.mbps) rate = i; int fq = -1; for (int i = 0; i < 4; i++) if (kFps[i] == c.fps) fq = i;
    bool bad = false, known = g_drv.latest.ok, newer = known && compareVersion(g_drv.installed, g_drv.latest.version) < 0; std::wstring keys; for (int i = 0; i < 6; i++) { bool busy = c.hk[i] && !g_hkOk[i] && g_capture < 0; bad |= busy; keys += (i ? L"," : L"") + (L"{\"name\":" + js(kHkName[i])) + L",\"key\":" + js(c.hk[i] ? keyName(c.hk[i]) : L"") + (busy ? L",\"busy\":true}" : L",\"busy\":false}"); }
    std::wstring warn = !g_exclusive.empty() && (c.osd || c.indicator) ? g_exclusive + L" está em tela cheia exclusiva, que esconde a sobreposição. Nas opções de vídeo do jogo, escolha \"Tela cheia em janela\"." : bad ? L"Outro programa está usando alguns atalhos. Feche-o ou troque os atalhos em Configurações." : L"";
    auto b = [](bool v) { return v ? L"true" : L"false"; }; std::wstring j = L"{\"state\":{"; auto num = [&](const wchar_t* k, int v) { j += fmtw(L"\"%ls\":%d,", k, v); }; auto str = [&](const wchar_t* k, const std::wstring& v) { j += fmtw(L"\"%ls\":", k) + js(v) + L","; }; auto boo = [&](const wchar_t* k, bool v) { j += fmtw(L"\"%ls\":%ls,", k, b(v)); };
    num(L"replayOn", c.replayOn); boo(L"running", s.running); num(L"buffered", (int)s.bufferedSec); num(L"replaySec", c.replaySec); num(L"lenIdx", len); str(L"clipLen", dur(c.replaySec)); boo(L"recording", s.recording); num(L"recSec", (int)s.recordSec); str(L"status", g_status); str(L"warn", warn);
    num(L"sys", c.sysAudio); num(L"mic", c.mic); num(L"sysVol", c.sysVol); num(L"micVol", c.micVol); num(L"sat", c.saturation); boo(L"satOk", g_colorOk);
    num(L"osd", c.osd); num(L"osdPos", c.osdPos); num(L"osdLevel", c.osdLevel); num(L"osdGraph", c.osdGraph); num(L"osdCores", c.osdCores); num(L"osdClip", c.osdClip); num(L"osdScale", c.osdScale); num(L"osdContrast", c.osdContrast); num(L"osdAlpha", c.osdAlpha); boo(L"fpsDenied", c.osd && statsGet().fpsDenied); boo(L"fpsAsked", g_fpsAsked);
    j += L"\"drv\":{"; str(L"installed", g_drv.installed); str(L"latest", known ? g_drv.latest.version : L""); str(L"line", driverLine()); boo(L"newer", newer); boo(L"busy", g_drv.busy); boo(L"installing", g_drv.installing); boo(L"checking", g_drv.checking); j += fmtw(L"\"pm\":%d},", g_drv.permille.load());
    num(L"clean", c.driverClean); num(L"only", c.driverOnly); num(L"auto", c.driverCheck); num(L"studio", c.driverStudio); num(L"rateIdx", rate); num(L"fpsIdx", fq); num(L"monitors", (int)listMonitors().size()); num(L"monitor", c.monitor); num(L"capture", g_capture); boo(L"autostart", autostart()); num(L"dot", c.indicator); num(L"indPos", c.indPos); str(L"folder", c.folder);
    j += L"\"keys\":[" + keys + L"]}}"; webSend(j);
}
static void webThumbs() {                                    // miniaturas em JPEG dentro da propria mensagem
    if (!g_web || !g_webReady) return; CLSID jpg = {0x557cf401, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}}; std::wstring j = L"{\"thumbs\":[";
    for (size_t i = 0; i < g_thumbs.size(); i++) { if (i) j += L","; IStream* st = nullptr; HGLOBAL h; std::wstring d; if (g_thumbs[i].bmp && SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &st))) { if (g_thumbs[i].bmp->Save(st, &jpg, nullptr) == Ok && SUCCEEDED(GetHGlobalFromStream(st, &h))) { STATSTG ss; st->Stat(&ss, STATFLAG_NONAME); DWORD in = ss.cbSize.LowPart, n = 0; void* p = GlobalLock(h); CryptBinaryToStringW((BYTE*)p, in, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &n); d.resize(n); CryptBinaryToStringW((BYTE*)p, in, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, &d[0], &n); d.resize(n); GlobalUnlock(h); } st->Release(); } j += d.empty() ? L"null" : L"\"data:image/jpeg;base64," + d + L"\""; }
    webSend(j + L"]}");
}
static void setKey(int k, int md) {                          // tecla apertada durante a troca de atalho
    if (g_capture < 0) return; if (k == VK_ESCAPE && !md) g_capture = -1; else if (k == VK_DELETE && !md) { g_cfg.hk[g_capture] = 0; g_capture = -1; } else if (md || (k >= VK_F1 && k <= VK_F24)) { int v = MAKELONG(k, md); for (auto& x : g_cfg.hk) if (x == v) x = 0; g_cfg.hk[g_capture] = v; g_capture = -1; } else return;
    g_cfg.save(); hotkeys(true); refresh();
}
static void webMessage(const std::wstring& m) {
    wchar_t id[16]; int a = 0, b = 0; if (swscanf(m.c_str(), L"%15ls %d %d", id, &a, &b) < 2) return; std::string n; for (wchar_t* p = id; *p; p++) n += (char)*p;
    if (n == "READY") { g_webReady = true; webState(); webThumbs(); if (g_slideIn) SetTimer(g_panel, T_SLIDE, 160, nullptr); return; } if (n == "KEY") { if (a > 0 && a < 256 && b >= 0 && b < 8) setKey(a, b); return; } if (n == "DOPEN") { if (!g_drv.latest.ok) checkDriver(true); return; }
    int k = 0; for (int i = 1; i <= A_THUMB; i++) if (n == kActName[i]) k = i; if (!k || a < 0 || a > 200) return;
    if (g_capture >= 0 && k != A_HK) { g_capture = -1; hotkeys(true); }
    if (k == A_SAT) { setSat(a); return; } if (isSlider(k)) { slide(k, k == A_OSCALE ? (a - 70) / 130.f : k == A_VSYS || k == A_VMIC ? a / 200.f : a / 100.f); return; }
    if ((k == A_LEN && a > 4) || (k == A_MBPS && a > 4) || ((k == A_FPS || k == A_SATP || k == A_IPOS) && a > 3) || ((k == A_HK || k == A_OPOS) && a > 5) || (k == A_OLEV && a > 2) || (k == A_DTYPE && a > 1) || (k == A_MON && a >= (int)listMonitors().size())) return;
    if (k == A_SAVE && (!g_cfg.replayOn || !engineStats().running)) { webSend(L"{\"clip\":false}"); return; } act(k, a);
}
static void webFail(const char* why, HRESULT hr) { logf("painel sem WebView2 (%s, 0x%08lx): usando o painel nativo", why, (unsigned long)hr); g_webOff = true; g_webTry = false; refresh(); if (g_panel && g_slideIn) SetTimer(g_panel, T_SLIDE, 1, nullptr); }
static void webClose() { g_webGen++; g_webReady = g_webTry = false; if (g_web) { g_web->Release(); g_web = nullptr; } if (g_wc) { g_wc->Close(); g_wc->Release(); g_wc = nullptr; } }
static bool resource(int id, const void*& p, DWORD& n) { HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA); if (!r) return false; n = SizeofResource(nullptr, r); p = LockResource(LoadResource(nullptr, r)); return p && n; }
static HMODULE webLoader() {                                 // a DLL da Microsoft vai dentro do .exe
    static HMODULE m; if (m) return m; const void* p; DWORD n, w = 0; if (!resource(101, p, n)) return nullptr; std::wstring f = appDataDir() + L"\\WebView2Loader.dll"; HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr); if (h == INVALID_HANDLE_VALUE) return nullptr; bool ok = WriteFile(h, p, n, &w, nullptr) && w == n; CloseHandle(h); return ok ? m = LoadLibraryW(f.c_str()) : nullptr;
}
static void webOpen() {
    if (g_webOff || !g_panel) return; HMODULE m = webLoader(); if (!m) { webFail("DLL", GetLastError()); return; }
    auto create = (HRESULT(STDAPICALLTYPE*)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*))(void*)GetProcAddress(m, "CreateCoreWebView2EnvironmentWithOptions"); if (!create) { webFail("funcao", 0); return; }
    unsigned gen = ++g_webGen; g_webTry = true;
    auto* env = new Handler<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment*>(kEnvDone, [gen](HRESULT hr, ICoreWebView2Environment* e) -> HRESULT {
        if (gen != g_webGen || !g_panel) return S_OK; if (FAILED(hr) || !e) { webFail("ambiente", hr); return S_OK; }
        auto* ctl = new Handler<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller*>(kCtlDone, [gen](HRESULT hr, ICoreWebView2Controller* c) -> HRESULT {
            if (gen != g_webGen || !g_panel) { if (c) c->Close(); return S_OK; } if (FAILED(hr) || !c) { webFail("janela", hr); return S_OK; }
            g_wc = c; c->AddRef(); c->get_CoreWebView2(&g_web); RECT r; GetClientRect(g_panel, &r); c->put_Bounds(r); c->put_ZoomFactor(g_k * 96. / GetDpiForSystem());
            ICoreWebView2Settings* st; if (SUCCEEDED(g_web->get_Settings(&st))) { st->put_AreDevToolsEnabled(FALSE); st->put_AreDefaultContextMenusEnabled(FALSE); st->put_IsStatusBarEnabled(FALSE); st->put_IsZoomControlEnabled(FALSE); st->Release(); }
            ICoreWebView2Controller2* c2; const IID i2 = {0xc979903e, 0xd4ca, 0x4228, {0x92, 0xeb, 0x47, 0xee, 0x3f, 0xa9, 0x6e, 0xab}}; if (SUCCEEDED(c->QueryInterface(i2, (void**)&c2))) { c2->put_DefaultBackgroundColor({255, 12, 15, 14}); c2->Release(); }
            EventRegistrationToken t; auto* msg = new Handler<ICoreWebView2WebMessageReceivedEventHandler, ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs*>(kMsg, [](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* a) -> HRESULT { LPWSTR s; if (SUCCEEDED(a->TryGetWebMessageAsString(&s))) { postText(WM_WEB, 0, s); CoTaskMemFree(s); } return S_OK; }); g_web->add_WebMessageReceived(msg, &t); msg->Release();
            auto* bad = new Handler<ICoreWebView2ProcessFailedEventHandler, ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*>(kFail, [](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*) -> HRESULT { PostMessageW(g_main, WM_WEB, 1, 0); return S_OK; }); g_web->add_ProcessFailed(bad, &t); bad->Release();
            const void* p; DWORD n; if (!resource(100, p, n)) { webFail("pagina", 0); return S_OK; } int k = MultiByteToWideChar(CP_UTF8, 0, (const char*)p, n, nullptr, 0); std::wstring html(k, 0); MultiByteToWideChar(CP_UTF8, 0, (const char*)p, n, &html[0], k); HRESULT nv = g_web->NavigateToString(html.c_str()); if (FAILED(nv)) { webFail("pagina", nv); return S_OK; }
            if (GetForegroundWindow() == g_panel) c->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC); return S_OK; });
        hr = e->CreateCoreWebView2Controller(g_panel, ctl); ctl->Release(); if (FAILED(hr)) webFail("janela", hr); return S_OK; });
    HRESULT hr = create(nullptr, (appDataDir() + L"\\painel").c_str(), nullptr, env); env->Release(); if (FAILED(hr)) webFail("ambiente", hr);
}
static std::atomic<unsigned> g_slideGen{0}; static bool g_closing; static int g_homeX;
static void slidePanel(bool in) {                            // desliza a janela junto com o monitor, fora da thread das mensagens
    unsigned gen = ++g_slideGen; HWND w = g_panel; RECT r; GetWindowRect(w, &r); int from = r.left, to = in ? g_homeX : g_homeX - (int)(r.right - r.left), y = r.top; double ms = in ? 520 : 320;
    std::thread([=] { LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a); int last = from;
        for (;;) { if (gen != g_slideGen) return; QueryPerformanceCounter(&b); double t = std::min(1.0, (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart / ms), e = in ? 1 - pow(1 - t, 4) : t * t * (3 - 2 * t); int x = from + (int)lround((to - from) * e);
            if (x != last) SetWindowPos(w, nullptr, last = x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS); if (t >= 1) break; if (FAILED(DwmFlush())) Sleep(7); }
        PostMessageW(w, WM_SLID, in, gen); }).detach();
}
static void slideInOnce() { if (g_panel && g_slideIn && !g_closing) { g_slideIn = false; KillTimer(g_panel, T_SLIDE); slidePanel(true); } }
static ULONGLONG g_awayAt;                                  // quando o painel se escondeu por perder o foco
static LRESULT CALLBACK panelProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    auto at = [&] { float x = GET_X_LPARAM(lp) / g_k, y = GET_Y_LPARAM(lp) / g_k; for (int i = (int)g_hits.size() - 1; i >= 0; i--) if (g_hits[i].r.Contains(x, y)) return i; return -1; };
    switch (m) {
    case WM_PAINT: { PAINTSTRUCT ps; HDC d = BeginPaint(w, &ps); if (g_webTry) { RECT r; GetClientRect(w, &r); HBRUSH b = CreateSolidBrush(RGB(12, 15, 14)); FillRect(d, &r, b); DeleteObject(b); EndPaint(w, &ps); return 0; } RECT r; GetClientRect(w, &r); HDC mdc = CreateCompatibleDC(d); HBITMAP b = CreateCompatibleBitmap(d, r.right, r.bottom); auto o = SelectObject(mdc, b); { Graphics g(mdc); g.SetSmoothingMode(SmoothingModeAntiAlias); g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit); g.ScaleTransform(g_k, g_k); drawPanel(g); } BitBlt(d, 0, 0, r.right, r.bottom, mdc, 0, 0, SRCCOPY); SelectObject(mdc, o); DeleteObject(b); DeleteDC(mdc); EndPaint(w, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_TIMER: if (wp == T_SLIDE) { slideInOnce(); return 0; } else { bool click = (GetAsyncKeyState(VK_LBUTTON) & 0x8001) != 0; POINT p; RECT r; GetCursorPos(&p); GetWindowRect(w, &r); if (click && !PtInRect(&r, p) && GetForegroundWindow() != w) PostMessageW(w, WM_AWAY, 0, 0); refresh(); return 0; }   // sem foco (janela de administrador na frente) nao chega WM_ACTIVATE
    case WM_NCHITTEST: { POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; ScreenToClient(w, &p); return HTCLIENT; }
    case WM_MOUSEMOVE: if (g_drag) slide(g_drag, (GET_X_LPARAM(lp) / g_k - 20) / (PW - 40)); else { int h = at(); if (h != g_hover) { g_hover = h; refresh(); } TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, w, 0}; TrackMouseEvent(&t); } return 0;
    case WM_MOUSELEAVE: g_hover = -1; refresh(); return 0;
    case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, LOWORD(lp) == HTCLIENT && g_hover >= 0 ? (LPCWSTR)IDC_HAND : (LPCWSTR)IDC_ARROW)); return TRUE;
    case WM_LBUTTONDOWN: { g_kb = false; if (g_capture >= 0) { g_capture = -1; hotkeys(true); } int h = at(); if (h < 0) return 0; g_focus = h; if (isSlider(g_hits[h].id)) { g_drag = g_hits[h].id; SetCapture(w); slide(g_drag, (GET_X_LPARAM(lp) / g_k - 20) / (PW - 40)); } else act(g_hits[h].id, g_hits[h].v); return 0; }
    case WM_LBUTTONUP: if (g_drag) { g_drag = 0; ReleaseCapture(); } return 0; case WM_CAPTURECHANGED: g_drag = 0; return 0;
    case WM_SYSCHAR: return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (g_capture >= 0) {
            int k = (int)wp; if (k == VK_CONTROL || k == VK_MENU || k == VK_SHIFT || k == VK_LWIN || k == VK_RWIN) return 0; setKey(k, (GetKeyState(VK_CONTROL) < 0 ? MOD_CONTROL : 0) | (GetKeyState(VK_MENU) < 0 ? MOD_ALT : 0) | (GetKeyState(VK_SHIFT) < 0 ? MOD_SHIFT : 0)); return 0; }
        if (m == WM_SYSKEYDOWN) break;
        if (wp == VK_ESCAPE) { if (g_tab) act(A_TAB, 0); else closePanel(); } else if (wp == VK_TAB && !g_hits.empty()) { g_kb = true; int n = (int)g_hits.size(); g_focus = (g_focus + (GetKeyState(VK_SHIFT) < 0 ? n - 1 + (g_focus < 0) : 1)) % n; refresh(); }
        else if (g_focus >= 0 && g_focus < (int)g_hits.size()) { Hit h = g_hits[g_focus]; if ((wp == VK_RETURN || wp == VK_SPACE) && !isSlider(h.id)) act(h.id, h.v); if (isSlider(h.id) && (wp == VK_LEFT || wp == VK_RIGHT)) slide(h.id, 0, wp == VK_LEFT ? -1 : 1); } return 0;
    case WM_ACTIVATE: if (LOWORD(wp) == WA_INACTIVE) PostMessageW(w, WM_AWAY, 0, 0); else if (g_wc) g_wc->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC); break;
    case WM_AWAY: if (HWND fg = GetForegroundWindow(); fg != w && GetAncestor(fg, GA_ROOT) != w && IsWindowEnabled(w)) { g_awayAt = GetTickCount64(); closePanel(); } return 0;   // clicou fora; desativada = escolhendo a pasta
    case WM_SLID: if (!wp && g_closing && (unsigned)lp == g_slideGen) dropPanel(); return 0;
    case WM_CLOSE: closePanel(); return 0;
    case WM_DESTROY: webClose(); g_panel = nullptr; g_thumbs.clear(); if (g_capture >= 0) { g_capture = -1; hotkeys(true); } return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}
static bool canSlide() { BOOL a = TRUE; SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &a, 0); POINT p{g_homeX - 8, 8}; return a && !MonitorFromPoint(p, MONITOR_DEFAULTTONULL); }   // sem animacao no Windows, ou com outra tela a esquerda: abre direto
static void dropPanel() { if (!g_panel) return; g_slideGen++; g_closing = false; webClose(); DestroyWindow(g_panel); SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1); }
static void closePanel() { if (!g_panel || g_closing) return; if (!canSlide()) { dropPanel(); return; } g_closing = true; slidePanel(false); }
static void showPanel(bool toggle) {
    if (g_closing) dropPanel();
    if (g_panel) { if (toggle && (GetForegroundWindow() == g_panel || GetActiveWindow() == g_panel)) closePanel(); else SetForegroundWindow(g_panel); return; }
    POINT c; GetCursorPos(&c); MONITORINFO mi{}; mi.cbSize = sizeof mi; GetMonitorInfoW(MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST), &mi); g_k = GetDpiForSystem() / 96.f; g_k = std::min(g_k, (mi.rcMonitor.bottom - mi.rcMonitor.top) / PH); int W = (int)(PW * g_k), H = mi.rcMonitor.bottom - mi.rcMonitor.top; g_tab = 0; loadThumbs();
    g_hover = g_focus = -1; g_kb = false; g_drv.installed = installedDriver();
    g_homeX = mi.rcMonitor.left; g_slideIn = canSlide();
    g_panel = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kPanel, L"VictusClip", WS_POPUP, g_slideIn ? g_homeX - W + 1 : g_homeX, mi.rcMonitor.top, W, H, nullptr, nullptr, g_inst, nullptr);
    GetAsyncKeyState(VK_LBUTTON);                             // esquece o clique que abriu o painel
    int round = 1; DwmSetWindowAttribute(g_panel, 33, &round, 4); BOOL dark = TRUE; DwmSetWindowAttribute(g_panel, 20, &dark, 4); SetTimer(g_panel, T_UI, 500, nullptr); ShowWindow(g_panel, SW_SHOW);
    DWORD ft = GetWindowThreadProcessId(GetForegroundWindow(), nullptr), me = GetCurrentThreadId(); AttachThreadInput(ft, me, TRUE); SetForegroundWindow(g_panel); SetFocus(g_panel); AttachThreadInput(ft, me, FALSE);
    if (g_slideIn) SetTimer(g_panel, T_SLIDE, g_webOff ? 1 : 2500, nullptr);   // entra quando a pagina avisar que esta' pronta
    webOpen();
}

// ---------- janela principal (invisivel) ----------
static LRESULT CALLBACK mainProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == g_taskbar && g_taskbar) { tray(NIM_ADD); return 0; }
    switch (m) {
    case WM_HOTKEY: { const int c[] = {CMD_SAVE, CMD_REC, CMD_REPLAY, CMD_PANEL, CMD_MIC, CMD_OSD}; if (wp >= 1 && wp <= 6) command(c[wp - 1]); return 0; }
    case WM_WEB: { auto* p = (std::wstring*)lp; if (wp == 1) { webClose(); webFail("processo", 0); } else if (g_panel) webMessage(*p); delete p; return 0; }
    case WM_THUMBS: { auto* t = (std::vector<Thumb>*)lp; if (g_panel) g_thumbs = *t; delete t; webThumbs(); refresh(); return 0; }
    case WM_STATS: osdDraw(); return 0;
    case WM_CMD: command((int)wp); return 0; case WM_COMMAND: command(LOWORD(wp)); return 0;
    case WM_TRAY:
        if (lp == WM_LBUTTONUP && GetTickCount64() - g_awayAt > 500) showPanel(false);
        if (lp == WM_RBUTTONUP) { HMENU h = CreatePopupMenu(); auto s = engineStats(); auto add = [&](int id, std::wstring t, int k, UINT f = 0) { if (k >= 0 && g_cfg.hk[k]) t += L"\t" + keyName(g_cfg.hk[k]); AppendMenuW(h, MF_STRING | f, id, t.c_str()); };
            add(CMD_SAVE, L"Salvar clipe", 0, g_cfg.replayOn ? 0 : MF_GRAYED); add(CMD_REC, s.recording ? L"Parar gravação" : L"Gravar", 1); add(CMD_REPLAY, L"Replay instantâneo", 2, g_cfg.replayOn ? MF_CHECKED : 0); add(CMD_MIC, L"Microfone", 4, g_cfg.mic ? MF_CHECKED : 0); add(CMD_OSD, L"Estatísticas na tela", 5, g_cfg.osd ? MF_CHECKED : 0); AppendMenuW(h, MF_SEPARATOR, 0, nullptr); add(CMD_PANEL, L"Abrir painel", 3); add(CMD_FOLDER, L"Abrir pasta dos clipes", -1); AppendMenuW(h, MF_SEPARATOR, 0, nullptr); add(CMD_QUIT, L"Sair", -1, g_drv.installing ? MF_GRAYED : 0);
            POINT p; GetCursorPos(&p); SetForegroundWindow(w); TrackPopupMenu(h, TPM_RIGHTBUTTON, p.x, p.y, 0, w, nullptr); PostMessageW(w, WM_NULL, 0, 0); DestroyMenu(h); } return 0;
    case WM_TOASTPIC: { if ((unsigned)wp == g_tgen) { std::unique_ptr<Bitmap> p(Bitmap::FromHBITMAP((HBITMAP)lp, nullptr)); if (p && p->GetLastStatus() == Ok) toastSet(toastDraw(g_t, p.get())); } DeleteObject((HBITMAP)lp); return 0; }
    case WM_TOASTEND: if ((unsigned)wp == g_tgen && g_toast) { DestroyWindow(g_toast); g_toast = nullptr; toastSet(nullptr); } return 0;
    case WM_CLIP: { auto* p = (std::wstring*)lp; webSend(wp ? L"{\"clip\":true}" : L"{\"clip\":false}"); if (wp) { g_lastClip = *p; if (g_panel) loadThumbs(); toast(L"Clipe salvo", clipLine(*p, g_clipSec), Cyan, 0xE73E, *p); } else toast(L"O clipe não foi salvo", L"Confira o espaço livre no disco", Red); delete p; refresh(); return 0; }
    case WM_RECDONE: { auto* p = (std::wstring*)lp; if (wp) { g_lastClip = *p; if (g_panel) loadThumbs(); toast(L"Gravação salva", clipLine(*p, g_recSec), Cyan, 0xE73E, *p); } else toast(L"A gravação teve erro de escrita", L"Confira o espaço livre no disco", Red); delete p; g_recWanted = false; tray(NIM_MODIFY); indicators(); refresh(); return 0; }
    case WM_FAIL: { auto* p = (std::wstring*)lp; g_status = *p; delete p; later([] { engineStop(); PostMessageW(g_main, WM_REFRESH, 0, 0); }); g_recWanted = false; if (g_retries++ < 6) SetTimer(w, T_RETRY, 5000, nullptr); else toast(L"A captura parou", g_status, Red); return 0; }   // driver reiniciou, etc.: tenta religar
    case WM_WARN: { auto* p = (std::wstring*)lp; toast(L"Aviso", *p, Amber); delete p; return 0; }
    case WM_REFRESH: { delete (std::wstring*)lp; if (wp == 1) { toast(L"Gravando", g_cfg.hk[1] ? keyName(g_cfg.hk[1]) + L" para parar" : L"Pare pelo painel", Red, 0xE7C8); } if (wp == 2) { g_recWanted = false; toast(L"Não foi possível gravar", g_status.empty() ? L"Confira a pasta dos clipes" : g_status, Red); } auto s = engineStats(); if (s.running) SetTimer(w, T_HEALTH, 20000, nullptr); tray(NIM_MODIFY); indicators(); refresh(); return 0; }
    case WM_DRVDONE:
        if (wp <= 1) { auto* d = (DriverInfo*)lp; g_drv.checking = false; g_drv.installed = installedDriver(); if (d->ok) { g_drv.latest = *d; if (!wp && compareVersion(g_drv.installed, d->version) < 0) tray(NIM_MODIFY, L"Driver NVIDIA novo", (L"Versão " + d->version + L" disponível. Abra o painel na aba Driver.").c_str()); } else if (wp) g_drv.msg = d->unknownGpu ? L"Sua placa não está na lista de drivers da NVIDIA." : L"Não consegui falar com a NVIDIA. Verifique a internet."; delete d; }
        else if (wp == 10) { g_drv.installing = true; g_pausedForDriver = true; engineStop(); tray(NIM_MODIFY); }          // solta a RTX antes de trocar o driver
        else { auto* e = (std::wstring*)lp; g_drv.busy = g_drv.installing = false; g_drv.permille = -1; g_pausedForDriver = false; g_drv.installed = installedDriver(); g_drv.msg = !e->empty() ? *e : wp == 12 ? L"Driver instalado. Reinicie o notebook para concluir." : L"Driver instalado."; delete e; g_retries = 0; syncEngine(); SetTimer(w, T_COLOR, 3000, nullptr); tray(NIM_MODIFY, L"Driver NVIDIA", g_drv.msg.c_str()); }
        refresh(); return 0;
    case WM_TIMER:
        if (wp == T_HOTKEY) { if (g_capture < 0) hotkeys(true); } else if (wp == T_DRIVER) { SetTimer(w, T_DRIVER, 24 * 3600 * 1000, nullptr); if (g_cfg.driverCheck) checkDriver(false); } else KillTimer(w, wp);
        if (wp == T_RETRY && !engineRunning()) syncEngine(); if (wp == T_HEALTH && engineRunning()) { g_retries = 0; g_status.clear(); refresh(); }
        if (wp == T_EXCL) checkExclusive();
        if (wp == T_IND) indicators();
        if (wp == T_SAVE) g_cfg.save();
        if (wp == T_COLOR) { int s = g_cfg.saturation; g_cfg.save(); later([s] { g_colorOk = applySaturation(s) || s == 100; PostMessageW(g_main, WM_REFRESH, 0, 0); }); } return 0;
    case WM_DISPLAYCHANGE: if (g_cfg.saturation != 100) SetTimer(w, T_COLOR, 1500, nullptr); return 0;
    case WM_POWERBROADCAST: if (wp == PBT_APMRESUMEAUTOMATIC) { if (!engineStats().recording) syncEngine(); if (g_cfg.saturation != 100) SetTimer(w, T_COLOR, 3000, nullptr); } return TRUE;
    case WM_QUERYENDSESSION: return TRUE; case WM_ENDSESSION: if (wp) { engineStop(); tray(NIM_DELETE); } return 0;
    case WM_DESTROY: if (g_panel) DestroyWindow(g_panel); if (g_dot) DestroyWindow(g_dot); hotkeys(false); statsStop(); later(nullptr); g_worker.join(); engineStop(); if (g_cfg.saturation != 100) applySaturation(100); tray(NIM_DELETE); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static int testMode(int sec, std::wstring dir) {             // teste sem interface: grava e salva um clipe
    std::atomic<int> left{2}; std::atomic<bool> bad{false}; EngineEvents e; e.clipSaved = e.recordStopped = [&](bool ok, std::wstring) { if (!ok) bad = true; left--; }; e.failed = e.warned = [&](std::wstring s) { logf("teste: %ls", s.c_str()); bad = true; };
    Config c = g_cfg; c.replayOn = 1; if (!engineStart(c, e)) return 2; Sleep(1000); if (!engineRecordStart(dir + L"\\gravacao.mp4")) return 3; Sleep(sec * 1000); FILETIME a, b, k1, u1; GetProcessTimes(GetCurrentProcess(), &a, &b, &k1, &u1); auto s = engineStats();
    engineSaveClip(dir + L"\\clipe.mp4"); engineRecordStop(); engineStop(); auto t = [](FILETIME f) { return (((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) / 1e7; };
    logf("teste: %llu quadros, %llu atrasados, buffer %.1f s / %.1f MB, CPU %.2f s em %d s", (unsigned long long)s.frames, (unsigned long long)s.late, s.bufferedSec, s.bufferMB, t(k1) + t(u1), sec + 1); return bad || left ? 4 : 0;
}

static void useSmallCores() {                               // em processador hibrido, deixa os nucleos rapidos inteiros para o jogo
    ULONG n = 0; GetSystemCpuSetInformation(nullptr, 0, &n, GetCurrentProcess(), 0); std::vector<BYTE> b(n); if (!n || !GetSystemCpuSetInformation((PSYSTEM_CPU_SET_INFORMATION)b.data(), n, &n, GetCurrentProcess(), 0)) return;
    BYTE lo = 255, hi = 0; std::vector<ULONG> ids; for (int pass = 0; pass < 2; pass++) for (ULONG i = 0; i < n;) { auto* c = (PSYSTEM_CPU_SET_INFORMATION)(b.data() + i); BYTE e = c->CpuSet.EfficiencyClass; if (!pass) { lo = std::min(lo, e); hi = std::max(hi, e); } else if (e == lo) ids.push_back(c->CpuSet.Id); i += c->Size; }
    if (lo < hi && ids.size() >= 4) SetProcessDefaultCpuSets(GetCurrentProcess(), ids.data(), (ULONG)ids.size());
}
int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR, int) {
    setlocale(LC_CTYPE, ".UTF8");
    g_inst = hi; int n; LPWSTR* av = CommandLineToArgvW(GetCommandLineW(), &n); auto has = [&](const wchar_t* s) { for (int i = 1; i < n; i++) if (!wcscmp(av[i], s)) return i; return 0; };
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (int i = has(L"--install-driver")) return i + 1 < n ? elevatedInstallMain(av[i + 1], has(L"--clean"), has(L"--only"), has(L"--dry-run")) : 1000;
    if (int i = has(L"--autostart")) { bool on = i + 1 < n && !wcscmp(av[i + 1], L"on"); g_cfg.load(); if (GetFileAttributesW(iniPath().c_str()) == INVALID_FILE_ATTRIBUTES) g_cfg.save(); setAutostart(on); return 0; }
    if (int i = has(L"--allow-fps")) return i + 1 < n ? allowFpsMain(av[i + 1]) : 1;
    g_cfg.load(); g_syncTest = has(L"--sync"); if (int i = has(L"--test")) return i + 2 < n ? testMode(_wtoi(av[i + 1]), av[i + 2]) : 1;
    if (has(L"--driver-info")) { auto d = queryLatestDriver(g_cfg.driverStudio); logf("driver instalado %ls, disponivel %ls (%ls) %ls", installedDriver().c_str(), d.version.c_str(), d.size.c_str(), d.url.c_str()); return !d.ok; }
    if (has(L"--driver-download")) { std::wstring err; std::atomic<bool> no{false}; auto p = downloadDriver(queryLatestDriver(false), [](double) {}, no, err); logf("download: %ls %ls", p.c_str(), err.c_str()); return p.empty(); }
    useSmallCores();
    HANDLE mx = CreateMutexW(nullptr, TRUE, g_teste ? L"VictusClip.Teste" : L"VictusClip.Instancia"); if (!mx || GetLastError() == ERROR_ALREADY_EXISTS) { HWND o = FindWindowW(kClass, nullptr); if (o) { AllowSetForegroundWindow(ASFW_ANY); PostMessageW(o, WM_CMD, has(L"--salvar") ? CMD_SAVE : has(L"--gravar") ? CMD_REC : has(L"--fps") ? CMD_OSD : has(L"--sair") ? CMD_QUIT : CMD_PANEL, 0); } return 0; }
    if (has(L"--sair") || has(L"--salvar") || has(L"--gravar") || has(L"--fps")) return 0;
    PROCESS_POWER_THROTTLING_STATE ps{}; ps.Version = 1; ps.ControlMask = 1 | 4; ps.StateMask = 0; SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &ps, sizeof ps);   // sem EcoQoS: senao o Windows atrasa a captura em segundo plano
    ULONG_PTR gt; GdiplusStartupInput gi; GdiplusStartup(&gt, &gi, nullptr); WNDCLASSW c{}; c.hInstance = hi; c.lpfnWndProc = mainProc; c.lpszClassName = kClass; RegisterClassW(&c); c.lpfnWndProc = panelProc; c.lpszClassName = kPanel; c.style = CS_DROPSHADOW; c.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW); c.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1)); RegisterClassW(&c); c.style = 0; c.lpfnWndProc = DefWindowProcW; c.lpszClassName = L"VictusClipOverlay"; RegisterClassW(&c);
    g_taskbar = RegisterWindowMessageW(L"TaskbarCreated"); bool first = GetFileAttributesW(iniPath().c_str()) == INVALID_FILE_ATTRIBUTES; if (first) { g_cfg.save(); if (!g_teste) setAutostart(true); }
    g_main = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"VictusClip", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, hi, nullptr); g_worker = std::thread(workerMain); SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, onForeground, 0, 0, WINEVENT_OUTOFCONTEXT); tray(NIM_ADD); hotkeys(true); syncEngine(); osdSync(); if (g_cfg.saturation != 100) SetTimer(g_main, T_COLOR, 500, nullptr); SetTimer(g_main, T_DRIVER, 60000, nullptr); if (!has(L"--tray")) showPanel(false);
    MSG m; while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); } GdiplusShutdown(gt); return 0;
}
