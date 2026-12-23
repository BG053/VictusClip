#pragma once
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <atomic>
#include <functional>

template <class T> struct Com {                       // ponteiro COM minimo
    T* p = nullptr;
    Com() {}
    Com(const Com& o) : p(o.p) { if (p) p->AddRef(); }
    Com& operator=(const Com& o) { if (o.p) o.p->AddRef(); reset(); p = o.p; return *this; }
    ~Com() { reset(); }
    void reset() { if (p) { T* t = p; p = nullptr; t->Release(); } }
    T** put() { reset(); return &p; }
    void** vput() { return (void**)put(); }
    T* operator->() const { return p; }
    operator T*() const { return p; }
};

inline int64_t now100() {                             // relogio QPC em unidades de 100 ns
    static const int64_t f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x.QuadPart; }();
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return c.QuadPart / f * 10000000 + c.QuadPart % f * 10000000 / f;
}

inline void background(const wchar_t* name) {           // tarefa sem pressa: nucleos economicos, em clock baixo
    SetThreadDescription(GetCurrentThread(), name);
    THREAD_POWER_THROTTLING_STATE s{}; s.Version = 1; s.ControlMask = s.StateMask = 1; SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &s, sizeof s);
}

struct Config {
    int replayOn = 1, replaySec = 150, mbps = 20, fps = 60;
    int sysAudio = 1, mic = 0, sysVol = 100, micVol = 100, monitor = 0, oldCapture = 0;   // oldCapture: volta para a duplicacao da tela
    int saturation = 100, driverStudio = 0, driverClean = 0, driverOnly = 0, driverCheck = 1, indicator = 1, indPos = 2;
    int osd = 0, osdPos = 4, osdLevel = 2, osdGraph = 1, osdCores = 1, osdScale = 100, osdContrast = 100, osdAlpha = 75, osdClip = 0;
    int hk[6] = {};                                       // MAKELONG(vk, mods)
    std::wstring folder;
    void load();
    void save();
};
extern Config g_cfg;

std::wstring appDataDir();                            // %LOCALAPPDATA%\VictusClip
void logf(const char* fmt, ...);
std::wstring fmtw(const wchar_t* fmt, ...);

// color.cpp - saturacao da tela (0..200, 100 = neutro). Devolve false se nenhuma tela aceitou.
bool applySaturation(int percent);

// driver.cpp
struct DriverInfo { std::wstring version, url, size, date; bool ok = false, unknownGpu = false; };
std::wstring installedDriver();
DriverInfo queryLatestDriver(bool studio);
int compareVersion(const std::wstring& a, const std::wstring& b);
// Baixa e confere assinatura. progress(0..1); cancel interrompe. Devolve caminho ou vazio (err preenchido).
std::wstring downloadDriver(const DriverInfo& d, std::function<void(double)> progress, std::atomic<bool>& cancel, std::wstring& err);
int runElevatedInstall(const std::wstring& pkg, bool clean, bool only, std::wstring& err);  // processo normal
int elevatedInstallMain(const std::wstring& pkg, bool clean, bool only, bool dryRun);        // processo elevado
bool verifyNvidiaSignature(const std::wstring& path, HANDLE h);
