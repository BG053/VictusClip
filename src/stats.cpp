// Leituras para a sobreposicao. FPS vem do ETW do Windows (eventos de Present), sem injetar nada no jogo.
#include "stats.h"
#include <initguid.h>
#include <evntrace.h>
#include <evntcons.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <winternl.h>
#include <lmcons.h>
#include <lmaccess.h>
#include <lmerr.h>
#include <sddl.h>
#include <shellapi.h>
#include <algorithm>
#include <mutex>
#include <thread>
#include <deque>
#include <math.h>

namespace {
const GUID kDxgi = {0xCA11C036, 0x0102, 0x4A2D, {0xA6, 0xAD, 0xF0, 0x3C, 0xFE, 0xD5, 0xD3, 0xC9}};
const GUID kD3d9 = {0x783ACA0A, 0x790E, 0x4D7F, {0x84, 0x51, 0xAA, 0x85, 0x05, 0x11, 0xC6, 0xB9}};
const GUID kKrnl = {0x802EC45A, 0x1E99, 0x4B83, {0x99, 0x20, 0x87, 0xC9, 0x82, 0x77, 0xBA, 0x9D}};
#ifndef EVENT_FILTER_TYPE_EVENT_ID
#define EVENT_FILTER_TYPE_EVENT_ID 0x80000200
struct EVENT_FILTER_EVENT_ID { BOOLEAN FilterIn; UCHAR Reserved; USHORT Count; USHORT Events[ANYSIZE_ARRAY]; };
#endif
const wchar_t* kSession = L"VictusClip-FPS";

std::mutex m; Stats cur; std::thread th, trc; HANDLE evStop; std::function<void()> cb;
std::mutex pm; DWORD target = 0; std::deque<int64_t> api, krn;           // instantes de Present do programa em foco
TRACEHANDLE session = 0, trace = INVALID_PROCESSTRACE_HANDLE; bool denied = false;

struct Props { EVENT_TRACE_PROPERTIES p; wchar_t name[64]; };
void props(Props& x) { memset(&x, 0, sizeof x); x.p.Wnode.BufferSize = sizeof x; x.p.Wnode.Flags = WNODE_FLAG_TRACED_GUID; x.p.Wnode.ClientContext = 1; x.p.LogFileMode = EVENT_TRACE_REAL_TIME_MODE; x.p.BufferSize = 64; x.p.MinimumBuffers = 4; x.p.MaximumBuffers = 16; x.p.FlushTimer = 1; x.p.LoggerNameOffset = offsetof(Props, name); }
void WINAPI onEvent(PEVENT_RECORD e) {
    USHORT id = e->EventHeader.EventDescriptor.Id; bool k = false;
    if (IsEqualGUID(e->EventHeader.ProviderId, kDxgi)) { if (id != 42 && id != 55) return; }
    else if (IsEqualGUID(e->EventHeader.ProviderId, kD3d9)) { if (id != 1) return; }
    else if (IsEqualGUID(e->EventHeader.ProviderId, kKrnl)) { if (id != 184) return; k = true; }
    else return;
    std::lock_guard<std::mutex> l(pm); if (e->EventHeader.ProcessId != target) return;
    auto& q = k ? krn : api; q.push_back(e->EventHeader.TimeStamp.QuadPart); if (q.size() > 20000) q.pop_front();
}
void enable(const GUID& g, std::vector<USHORT> ids, ULONGLONG kw) {
    std::vector<BYTE> b(offsetof(EVENT_FILTER_EVENT_ID, Events) + sizeof(USHORT) * ids.size()); auto* f = (EVENT_FILTER_EVENT_ID*)b.data(); f->FilterIn = TRUE; f->Count = (USHORT)ids.size(); for (size_t i = 0; i < ids.size(); i++) f->Events[i] = ids[i];
    EVENT_FILTER_DESCRIPTOR d{}; d.Ptr = (ULONGLONG)f; d.Size = (ULONG)b.size(); d.Type = EVENT_FILTER_TYPE_EVENT_ID; ENABLE_TRACE_PARAMETERS p{}; p.Version = ENABLE_TRACE_PARAMETERS_VERSION_2; p.EnableFilterDesc = &d; p.FilterDescCount = 1;
    ULONG r = EnableTraceEx2(session, &g, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, kw, 0, 0, &p); if (r) logf("ETW: provedor recusado (%lu)", r);
}
void etwStart() {
    Props x; props(x); ULONG r = StartTraceW(&session, kSession, &x.p);
    if (r == ERROR_ALREADY_EXISTS) { props(x); ControlTraceW(0, kSession, &x.p, EVENT_TRACE_CONTROL_STOP); props(x); r = StartTraceW(&session, kSession, &x.p); }   // sobrou de uma queda anterior
    denied = r == ERROR_ACCESS_DENIED; if (r) { session = 0; logf("ETW: %lu", r); return; }
    enable(kDxgi, {42, 55}, 0); enable(kD3d9, {1}, 0); enable(kKrnl, {184}, 0x8000000);
    EVENT_TRACE_LOGFILEW lf{}; lf.LoggerName = (LPWSTR)kSession; lf.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP; lf.EventRecordCallback = onEvent;
    trace = OpenTraceW(&lf); if (trace != INVALID_PROCESSTRACE_HANDLE) trc = std::thread([] { background(L"etw"); ProcessTrace(&trace, 1, nullptr, nullptr); });
}
void etwStop() {
    if (session) { Props x; props(x); ControlTraceW(session, nullptr, &x.p, EVENT_TRACE_CONTROL_STOP); session = 0; }
    if (trace != INVALID_PROCESSTRACE_HANDLE) CloseTrace(trace);
    if (trc.joinable()) trc.join(); trace = INVALID_PROCESSTRACE_HANDLE;
}

struct Nvml {
    HMODULE h = nullptr; void* dev = nullptr; struct U { unsigned g, m; }; struct M { unsigned long long t, f, u; };
    int (*util)(void*, U*); int (*temp)(void*, int, unsigned*); int (*clk)(void*, int, unsigned*); int (*pow)(void*, unsigned*); int (*mem)(void*, M*); int (*down)();
    void open() {
        h = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); if (!h) return; auto init = (int (*)())GetProcAddress(h, "nvmlInit_v2"); auto by = (int (*)(unsigned, void**))GetProcAddress(h, "nvmlDeviceGetHandleByIndex_v2");
        util = (decltype(util))GetProcAddress(h, "nvmlDeviceGetUtilizationRates"); temp = (decltype(temp))GetProcAddress(h, "nvmlDeviceGetTemperature"); clk = (decltype(clk))GetProcAddress(h, "nvmlDeviceGetClockInfo"); pow = (decltype(pow))GetProcAddress(h, "nvmlDeviceGetPowerUsage"); mem = (decltype(mem))GetProcAddress(h, "nvmlDeviceGetMemoryInfo"); down = (decltype(down))GetProcAddress(h, "nvmlShutdown");
        if (!init || !by || !util || !temp || !clk || !pow || !mem || !down || init() || by(0, &dev)) dev = nullptr;
    }
    void read(Stats& s) { if (!dev) return; U u; unsigned v; M x; if (util(dev, &u)) return; s.gpuOk = true; s.gpu = u.g; if (!temp(dev, 0, &v)) s.gpuTemp = v; if (!clk(dev, 0, &v)) s.gpuMHz = v; if (!pow(dev, &v)) s.gpuW = v / 1000.0; if (!mem(dev, &x)) { s.vram = x.u / 1073741824.0; s.vramTotal = x.t / 1073741824.0; } }
    void close() { if (dev && down) down(); if (h) FreeLibrary(h); h = nullptr; dev = nullptr; }
};

void loop() {
    background(L"estatisticas"); LARGE_INTEGER qf; QueryPerformanceFrequency(&qf); Nvml nv; nv.open(); etwStart();
    PDH_HQUERY q = nullptr; PDH_HCOUNTER cPerf = nullptr, cFreq = nullptr, cTemp = nullptr;
    if (!PdhOpenQueryW(nullptr, 0, &q)) { PdhAddEnglishCounterW(q, L"\\Processor Information(*)\\% Processor Performance", 0, &cPerf); PdhAddEnglishCounterW(q, L"\\Processor Information(*)\\Processor Frequency", 0, &cFreq); if (PdhAddEnglishCounterW(q, L"\\Thermal Zone Information(*)\\High Precision Temperature", 0, &cTemp)) cTemp = nullptr; PdhCollectQueryData(q); }
    typedef SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION Spi; SYSTEM_INFO si; GetSystemInfo(&si); std::vector<Spi> a(si.dwNumberOfProcessors), b(si.dwNumberOfProcessors); auto nq = (NTSTATUS(NTAPI*)(int, PVOID, ULONG, PULONG))GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
    nq(8, a.data(), (ULONG)(a.size() * sizeof(Spi)), nullptr); std::deque<float> hist; std::vector<double> all; DWORD last = 0;
    while (WaitForSingleObject(evStop, 500) == WAIT_TIMEOUT) {
        Stats s; s.fpsDenied = denied; DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        if (pid != last) { std::lock_guard<std::mutex> l(pm); target = pid; api.clear(); krn.clear(); hist.clear(); last = pid; }
        if (session) {
            Props x; props(x); ControlTraceW(session, nullptr, &x.p, EVENT_TRACE_CONTROL_FLUSH); Sleep(15);             // sem isto o Windows entrega so' 1x por segundo
            LARGE_INTEGER n; QueryPerformanceCounter(&n); std::vector<int64_t> t;
            { std::lock_guard<std::mutex> l(pm); for (auto* d : {&api, &krn}) while (!d->empty() && d->front() < n.QuadPart - 30 * qf.QuadPart) d->pop_front(); auto& d = api.empty() ? krn : api; t.assign(d.begin(), d.end()); }
            std::sort(t.begin(), t.end()); size_t i = std::lower_bound(t.begin(), t.end(), n.QuadPart - qf.QuadPart) - t.begin(), k = t.size() - i;
            if (k >= 2) {                                    // media do ultimo segundo; media e 1% pior dos ultimos 30 s
                s.fps = (k - 1) * (double)qf.QuadPart / std::max<int64_t>(1, t.back() - t[i]); all.clear(); for (size_t j = 1; j < t.size(); j++) all.push_back((t[j] - t[j - 1]) / (double)qf.QuadPart);
                double sum = 0; for (double v : all) sum += v; s.fpsAvg = all.size() / std::max(1e-6, sum); std::sort(all.rbegin(), all.rend()); size_t w = std::max<size_t>(1, all.size() / 100); sum = 0; for (size_t j = 0; j < w; j++) sum += all[j]; s.fpsLow = w / std::max(1e-6, sum); sum = 0; for (size_t j = 0; j < w; j++) sum += all[all.size() - 1 - j]; s.fpsMax = w / std::max(1e-6, sum);
            }
            hist.push_back(s.fps < 0 ? 0 : (float)s.fps); if (hist.size() > 60) hist.pop_front(); s.fpsHist.assign(hist.begin(), hist.end());
        }
        nq(8, b.data(), (ULONG)(b.size() * sizeof(Spi)), nullptr); double tot = 0;
        for (size_t i = 0; i < b.size(); i++) { double idle = (double)(b[i].IdleTime.QuadPart - a[i].IdleTime.QuadPart), all2 = (double)(b[i].KernelTime.QuadPart - a[i].KernelTime.QuadPart + b[i].UserTime.QuadPart - a[i].UserTime.QuadPart); float u = all2 > 0 ? (float)std::max(0.0, std::min(100.0, 100 - 100 * idle / all2)) : 0; s.cores.push_back(u); tot += u; } a = b; s.cpu = tot / std::max<size_t>(1, b.size());
        if (q && !PdhCollectQueryData(q)) {
            auto arr = [](PDH_HCOUNTER c, DWORD fl) { std::vector<double> v; DWORD sz = 0, n = 0; if (!c || PdhGetFormattedCounterArrayW(c, fl, &sz, &n, nullptr) != (PDH_STATUS)PDH_MORE_DATA) return v; std::vector<BYTE> z(sz); auto* it = (PDH_FMT_COUNTERVALUE_ITEM_W*)z.data(); if (!PdhGetFormattedCounterArrayW(c, fl, &sz, &n, it)) for (DWORD i = 0; i < n; i++) if (!wcsstr(it[i].szName, L"_Total")) v.push_back(it[i].FmtValue.doubleValue); return v; };
            auto p = arr(cPerf, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100), f = arr(cFreq, PDH_FMT_DOUBLE); if (!p.empty() && p.size() == f.size()) { double sum = 0; for (size_t i = 0; i < p.size(); i++) { double g = p[i] * f[i] / 1e5; sum += g; s.cpuGHzMax = std::max(s.cpuGHzMax, g); } s.cpuGHz = sum / p.size(); }
            DWORD sz = 0, n = 0; if (cTemp && PdhGetFormattedCounterArrayW(cTemp, PDH_FMT_DOUBLE, &sz, &n, nullptr) == (PDH_STATUS)PDH_MORE_DATA) { std::vector<BYTE> z(sz); auto* it = (PDH_FMT_COUNTERVALUE_ITEM_W*)z.data(); if (!PdhGetFormattedCounterArrayW(cTemp, PDH_FMT_DOUBLE, &sz, &n, it)) for (DWORD i = 0; i < n; i++) { double c = it[i].FmtValue.doubleValue / 10 - 273.15; if (c > 0 && c < 125) s.cpuTemp = std::max(s.cpuTemp, c); } }
        }
        nv.read(s); MEMORYSTATUSEX ms; ms.dwLength = sizeof ms; GlobalMemoryStatusEx(&ms); s.ramTotal = ms.ullTotalPhys / 1073741824.0; s.ram = s.ramTotal - ms.ullAvailPhys / 1073741824.0;
        HANDLE h = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr; if (h) { PROCESS_MEMORY_COUNTERS c; if (GetProcessMemoryInfo(h, &c, sizeof c)) s.appRam = c.WorkingSetSize / 1073741824.0; CloseHandle(h); }
        { std::lock_guard<std::mutex> l(m); cur = s; } if (cb) cb();
    }
    if (q) PdhCloseQuery(q); etwStop(); nv.close();
}
}
void statsStart(std::function<void()> f) { if (th.joinable()) return; cb = f; target = 0; evStop = CreateEventW(nullptr, TRUE, FALSE, nullptr); th = std::thread(loop); }
void statsStop() { if (!th.joinable()) return; SetEvent(evStop); th.join(); CloseHandle(evStop); std::lock_guard<std::mutex> l(m); cur = Stats(); }
Stats statsGet() { std::lock_guard<std::mutex> l(m); return cur; }

int allowFpsMain(const std::wstring& sid) {
    PSID u = nullptr, g = nullptr; BYTE ub[SECURITY_MAX_SID_SIZE]; if (!ConvertStringSidToSidW(sid.c_str(), &u)) { DWORD us = sizeof ub, dl = 256; wchar_t dn[256]; SID_NAME_USE ut; if (!LookupAccountNameW(nullptr, sid.c_str(), ub, &us, dn, &dl, &ut)) return 1; u = ub; }
    if (!ConvertStringSidToSidW(L"S-1-5-32-559", &g)) return 1;
    wchar_t n[256], d[256]; DWORD a = 256, b = 256; SID_NAME_USE t; if (!LookupAccountSidW(nullptr, g, n, &a, d, &b, &t)) return 2;   // o nome do grupo muda com o idioma
    LOCALGROUP_MEMBERS_INFO_0 mi{u}; NET_API_STATUS r = NetLocalGroupAddMembers(nullptr, n, 0, (BYTE*)&mi, 1); logf("permissao de FPS: %lu", r); return r == ERROR_MEMBER_IN_ALIAS ? 0 : (int)r;
}
int requestAllowFps() {
    HANDLE t; BYTE b[256]; DWORD n; LPWSTR s; if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return -1; bool ok = GetTokenInformation(t, TokenUser, b, sizeof b, &n) && ConvertSidToStringSidW(((TOKEN_USER*)b)->User.Sid, &s); CloseHandle(t); if (!ok) return -1;
    std::wstring a = std::wstring(L"--allow-fps ") + s; LocalFree(s); wchar_t me[MAX_PATH]; GetModuleFileNameW(nullptr, me, MAX_PATH);
    SHELLEXECUTEINFOW x{}; x.cbSize = sizeof x; x.fMask = SEE_MASK_NOCLOSEPROCESS; x.lpVerb = L"runas"; x.lpFile = me; x.lpParameters = a.c_str(); x.nShow = SW_HIDE; if (!ShellExecuteExW(&x) || !x.hProcess) return -1;
    WaitForSingleObject(x.hProcess, 30000); DWORD c = 1; GetExitCodeProcess(x.hProcess, &c); CloseHandle(x.hProcess); return (int)c;
}
