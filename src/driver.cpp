// Drivers da NVIDIA: consulta a API publica de drivers da NVIDIA, baixa do servidor deles,
// confere a assinatura digital e chama o instalador oficial.
#include "common.h"
#include <winhttp.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dxgi.h>
#include <memory>

namespace {
struct H { HINTERNET h; H(HINTERNET x = nullptr) : h(x) {} ~H() { if (h) WinHttpCloseHandle(h); } operator HINTERNET() const { return h; } };
bool hostOk(const std::wstring& h, const wchar_t* suffix) { size_t n = wcslen(suffix); return h.size() >= n && !_wcsicmp(h.c_str() + h.size() - n, suffix); }

// GET por HTTPS; sink recebe os blocos. from > 0 continua download.
bool httpGet(const std::wstring& url, const wchar_t* suffix, uint64_t from, std::function<bool(uint64_t total, bool resumed)> begin, std::function<bool(const char*, DWORD)> sink) {
    wchar_t host[256] = {}, path[2048] = {}; URL_COMPONENTSW u{}; u.dwStructSize = sizeof u; u.lpszHostName = host; u.dwHostNameLength = 256; u.lpszUrlPath = path; u.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &u) || u.nScheme != INTERNET_SCHEME_HTTPS || !hostOk(host, suffix)) return false;
    H s(WinHttpOpen(L"VictusClip/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0)); if (!s) return false;
    WinHttpSetTimeouts(s, 10000, 10000, 20000, 30000);
    H c(WinHttpConnect(s, host, INTERNET_DEFAULT_HTTPS_PORT, 0)); if (!c) return false;
    H r(WinHttpOpenRequest(c, L"GET", path, nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE)); if (!r) return false;
    if (from) WinHttpAddRequestHeaders(r, fmtw(L"Range: bytes=%llu-", (unsigned long long)from).c_str(), (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
    if (!WinHttpSendRequest(r, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(r, nullptr)) return false;
    DWORD code = 0, n = sizeof code; WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &n, nullptr);
    if (code != 200 && code != 206) return false;
    wchar_t len[32] = {}; n = sizeof len; WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, len, &n, nullptr); uint64_t total = _wcstoui64(len, nullptr, 10);
    if (begin && !begin(total, code == 206)) return false;
    std::vector<char> b(1 << 18);
    for (;;) { DWORD got = 0; if (!WinHttpReadData(r, b.data(), (DWORD)b.size(), &got)) return false; if (!got) return true; if (!sink(b.data(), got)) return false; }
}
std::wstring field(const std::string& j, const char* k) {
    std::string p = std::string("\"") + k + "\""; size_t i = j.find(p); if (i == std::string::npos) return L"";
    i = j.find('"', j.find(':', i + p.size())); size_t e = i == std::string::npos ? i : j.find('"', i + 1); if (e == std::string::npos) return L"";
    return std::wstring(j.begin() + i + 1, j.begin() + e);
}
std::string gpuName() {                                       // "NVIDIA GeForce RTX 3050 6GB Laptop GPU" -> "GeForce RTX 3050 Laptop GPU" (nome usado pelo site)
    Com<IDXGIFactory1> f; if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), f.vput()))) return ""; Com<IDXGIAdapter1> a;
    for (int i = 0; f->EnumAdapters1(i, a.put()) == S_OK; i++) { DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d); if (d.VendorId != 0x10DE) continue; std::string n, o; for (wchar_t* p = d.Description; *p; p++) n += (char)*p;
        if (n.rfind("NVIDIA ", 0) == 0) n.erase(0, 7);
        for (size_t i = 0; i < n.size();) { size_t e = n.find(' ', i); if (e == std::string::npos) e = n.size(); std::string w = n.substr(i, e - i); i = e + 1; if (w.size() > 2 && isdigit(w[0]) && w.substr(w.size() - 2) == "GB") continue; o += (o.empty() ? "" : " ") + w; } return o; }
    return "";
}
std::wstring selfPath() { wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH); return p; }
int runWait(std::wstring cmd, const std::wstring& dir, bool hide) {
    STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi;
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, hide ? CREATE_NO_WINDOW : 0, nullptr, dir.empty() ? nullptr : dir.c_str(), &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, INFINITE); DWORD c = 0; GetExitCodeProcess(pi.hProcess, &c); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return (int)c;
}
void removeTree(const std::wstring& d) {
    std::wstring z = d; z.push_back(0); z.push_back(0);
    SHFILEOPSTRUCTW o{}; o.wFunc = FO_DELETE; o.pFrom = z.c_str(); o.fFlags = FOF_NO_UI; SHFileOperationW(&o);
}
}

std::wstring installedDriver() {
    Com<IDXGIFactory1> f; if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), f.vput()))) return L"";
    Com<IDXGIAdapter1> a;
    for (int i = 0; f->EnumAdapters1(i, a.put()) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d); LARGE_INTEGER v;
        if (d.VendorId == 0x10DE && SUCCEEDED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &v))) {
            int n = (HIWORD(v.LowPart) % 10) * 10000 + LOWORD(v.LowPart); return fmtw(L"%d.%02d", n / 100, n % 100); }   // 32.0.16.2147 -> 621.47
    }
    return L"";
}
int compareVersion(const std::wstring& a, const std::wstring& b) {
    int a1 = 0, a2 = 0, b1 = 0, b2 = 0; swscanf(a.c_str(), L"%d.%d", &a1, &a2); swscanf(b.c_str(), L"%d.%d", &b1, &b2);
    return a1 != b1 ? (a1 < b1 ? -1 : 1) : a2 != b2 ? (a2 < b2 ? -1 : 1) : 0;
}
DriverInfo queryLatestDriver(bool studio) {
    std::string x, j, gpu = gpuName(); DriverInfo d; if (gpu.empty()) return d;     // o codigo do produto vem da lista publica da NVIDIA: cada placa recebe o pacote certo
    if (!httpGet(L"https://www.nvidia.com/Download/API/lookupValueSearch.aspx?TypeID=3", L".nvidia.com", 0, nullptr, [&](const char* p, DWORD n) { x.append(p, n); return x.size() < (4u << 20); })) return d;
    size_t at = x.find("<Name>" + gpu + "</Name>"), par = at == std::string::npos ? at : x.rfind("ParentID=\"", at), val = at == std::string::npos ? at : x.find("<Value>", at); if (par == std::string::npos || val == std::string::npos) { d.unknownGpu = true; logf("placa fora da lista da NVIDIA: %s", gpu.c_str()); return d; }
    int fam = atoi(x.c_str() + par + 10), prod = atoi(x.c_str() + val + 7); OSVERSIONINFOW os{}; os.dwOSVersionInfoSize = sizeof os; auto rv = (LONG(WINAPI*)(OSVERSIONINFOW*))GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"); if (rv) rv(&os);
    if (!httpGet(fmtw(L"https://gfwsl.geforce.com/services_toolkit/services/com/nvidia/services/AjaxDriverService.php?func=DriverManualLookup&psfid=%d&pfid=%d&osID=%d&languageCode=1033&beta=0&isWHQL=0&dltype=-1&dch=1&upCRD=%d&qnf=0&sort1=0&numberOfResults=1", fam, prod, os.dwBuildNumber >= 22000 ? 135 : 57, studio),
                 L".geforce.com", 0, nullptr, [&](const char* p, DWORD n) { j.append(p, n); return j.size() < (4u << 20); })) return d;
    d.version = field(j, "Version"); d.url = field(j, "DownloadURL"); d.size = field(j, "DownloadURLFileSize"); d.date = field(j, "ReleaseDateTime");
    int a, b; d.ok = swscanf(d.version.c_str(), L"%d.%d", &a, &b) == 2 && d.version.find_first_not_of(L"0123456789.") == std::wstring::npos && d.url.rfind(L"https://", 0) == 0;
    return d;
}

bool verifyNvidiaSignature(const std::wstring& path, HANDLE h) {
    WINTRUST_FILE_INFO fi{}; fi.cbStruct = sizeof fi; fi.pcwszFilePath = path.c_str(); fi.hFile = h;
    WINTRUST_DATA w{}; w.cbStruct = sizeof w; w.dwUIChoice = WTD_UI_NONE; w.fdwRevocationChecks = WTD_REVOKE_NONE; w.dwUnionChoice = WTD_CHOICE_FILE; w.pFile = &fi; w.dwStateAction = WTD_STATEACTION_VERIFY;
    GUID act = WINTRUST_ACTION_GENERIC_VERIFY_V2; bool ok = false;
    if (WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &act, &w) == ERROR_SUCCESS) {
        auto pd = WTHelperProvDataFromStateData(w.hWVTStateData); auto sg = pd ? WTHelperGetProvSignerFromChain(pd, 0, FALSE, 0) : nullptr; auto ct = sg ? WTHelperGetProvCertFromChain(sg, 0) : nullptr;
        wchar_t nm[256] = {}; if (ct) CertGetNameStringW(ct->pCert, CERT_NAME_ATTR_TYPE, 0, (void*)szOID_ORGANIZATION_NAME, nm, 256);
        ok = !wcscmp(nm, L"NVIDIA Corporation");
    }
    w.dwStateAction = WTD_STATEACTION_CLOSE; WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &act, &w); return ok;
}

std::wstring downloadDriver(const DriverInfo& d, std::function<void(double)> progress, std::atomic<bool>& cancel, std::wstring& err) {
    std::wstring dir = appDataDir() + L"\\driver"; CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring name = d.url.substr(d.url.find_last_of(L'/') + 1);
    if (name.empty() || name.find_first_of(L"\\/:*?\"<>|%") != std::wstring::npos || name.size() < 5 || _wcsicmp(name.c_str() + name.size() - 4, L".exe")) { err = L"Endereço de download inesperado."; return L""; }
    std::wstring fin = dir + L"\\" + name, part = fin + L".part";
    auto good = [&](const std::wstring& p) { HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); if (h == INVALID_HANDLE_VALUE) return false; bool k = verifyNvidiaSignature(p, h); CloseHandle(h); return k; };
    if (good(fin)) { progress(1); return fin; }
    HANDLE f = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { err = L"Não foi possível gravar o download."; return L""; }
    LARGE_INTEGER sz{}; bool done = false;
    for (int t = 0; t < 4 && !done && !cancel; t++) {        // queda de rede: continua de onde parou
        LARGE_INTEGER z{}; SetFilePointerEx(f, z, &sz, FILE_END); uint64_t have = sz.QuadPart, total = 0;
        done = httpGet(d.url, L".download.nvidia.com", have, [&](uint64_t n, bool res) { if (!res) { LARGE_INTEGER o{}; SetFilePointerEx(f, o, nullptr, FILE_BEGIN); SetEndOfFile(f); have = 0; } total = have + n; return true; },
            [&](const char* p, DWORD n) { DWORD w; if (cancel || !WriteFile(f, p, n, &w, nullptr) || w != n) return false; have += n; if (total) progress((double)have / total); return true; }) && (!total || have == total);
        if (!done && !cancel) Sleep(1500);
    }
    CloseHandle(f);
    if (cancel) { err = L"Download cancelado."; return L""; }
    if (!done) { err = L"O download falhou. Verifique a internet e tente de novo."; return L""; }
    if (!good(part)) { DeleteFileW(part.c_str()); err = L"A assinatura da NVIDIA não confere. O arquivo foi apagado."; return L""; }
    MoveFileExW(part.c_str(), fin.c_str(), MOVEFILE_REPLACE_EXISTING); return fin;
}

int runElevatedInstall(const std::wstring& pkg, bool clean, bool only, std::wstring& err) {
    std::wstring a = L"--install-driver \"" + pkg + L"\"" + (clean ? L" --clean" : L"") + (only ? L" --only" : L""), me = selfPath();
    SHELLEXECUTEINFOW s{}; s.cbSize = sizeof s; s.fMask = SEE_MASK_NOCLOSEPROCESS; s.lpVerb = L"runas"; s.lpFile = me.c_str(); s.lpParameters = a.c_str(); s.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&s) || !s.hProcess) { err = L"A instalação precisa da permissão de administrador."; return -1; }
    WaitForSingleObject(s.hProcess, INFINITE); DWORD c = 0; GetExitCodeProcess(s.hProcess, &c); CloseHandle(s.hProcess); return (int)c;
}

// Roda como administrador. Extrai em pasta que so' administradores alteram, para ninguem trocar arquivos no meio.
int elevatedInstallMain(const std::wstring& pkg, bool clean, bool only, bool dry) {
    HANDLE h = CreateFileW(pkg.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 1001;
    int rc = 1002; PWSTR pf = nullptr; SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &pf);
    std::wstring dir = std::wstring(pf) + fmtw(L"\\VictusClip-driver-%lu", GetCurrentProcessId()); CoTaskMemFree(pf);
    wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);
    if (verifyNvidiaSignature(pkg, h) && CreateDirectoryW(dir.c_str(), nullptr)) {
        std::wstring cmd = L"\"" + std::wstring(sys) + L"\\tar.exe\" -xf \"" + pkg + L"\" -C \"" + dir + L"\"";
        if (only) for (auto x : {L"NvApp", L"NvApp.MessageBus", L"NvBackend", L"NvCpl", L"NvContainer", L"NvTelemetry", L"NvDLISR", L"NvVAD", L"ShadowPlay", L"FrameViewSDK"}) cmd += std::wstring(L" --exclude \"") + x + L"\" --exclude \"" + x + L"/*\"";
        rc = runWait(cmd, L"", true) ? 1003 : 0;
        if (!rc && only) {                                   // o setup.cfg cita paginas que vem dentro do NVIDIA App
            FILE* f = _wfopen((dir + L"\\setup.cfg").c_str(), L"rb"); std::string t, o; char b[8192]; size_t n;
            if (f) { while ((n = fread(b, 1, sizeof b, f))) t.append(b, n); fclose(f); }
            for (size_t i = 0; i < t.size();) { size_t e = t.find('\n', i); e = e == std::string::npos ? t.size() : e + 1; std::string l = t.substr(i, e - i); i = e;
                if (l.find("name=\"EulaHtmlFileFullPath\"") == std::string::npos && l.find("name=\"FunctionalConsentFilePath\"") == std::string::npos && l.find("name=\"PrivacyFilePath\"") == std::string::npos) o += l; }
            f = o.empty() ? nullptr : _wfopen((dir + L"\\setup.cfg").c_str(), L"wb"); if (!f) rc = 1004; else { if (fwrite(o.data(), 1, o.size(), f) != o.size()) rc = 1004; fclose(f); }
        }
        std::wstring setup = dir + L"\\setup.exe";
        if (!rc) { HANDLE s = CreateFileW(setup.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); if (s == INVALID_HANDLE_VALUE || !verifyNvidiaSignature(setup, s)) rc = 1005; if (s != INVALID_HANDLE_VALUE) CloseHandle(s); }
        if (!rc) {
            std::wstring run = L"\"" + setup + L"\" -passive -noeula -nofinish -noreboot -nosplash" + (clean ? L" -clean" : L"");
            logf("instalador: %ls", run.c_str());
            if (dry) { WIN32_FIND_DATAW fd; HANDLE k = FindFirstFileW((dir + L"\\*").c_str(), &fd); do logf("  %ls", fd.cFileName); while (FindNextFileW(k, &fd)); FindClose(k); }
            else rc = runWait(run, dir, false);
        }
        removeTree(dir);
    }
    CloseHandle(h); logf("instalacao do driver: codigo %d%s", rc, dry ? " (simulacao)" : ""); return rc;
}
