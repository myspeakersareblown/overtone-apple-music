// overtone.exe: attaches the Overtone core to Apple Music through XAML Diagnostics and controls it.
// Run `overtone help` for the commands.
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../shared/overtone.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using IxdeFn = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);

namespace {

long long MsSince(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
}

std::wstring HrText(HRESULT hr) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   hr, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring s = buf ? buf : L"";
    LocalFree(buf);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r')) s.pop_back();
    return s;
}

fs::path ExeDir() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf).parent_path();
}

fs::path DataDir() {
    PWSTR docs = nullptr;
    fs::path p;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs))) p = fs::path(docs) / L"Overtone";
    CoTaskMemFree(docs);
    return p;
}

void EnsureDataDir(const fs::path& data) {
    std::error_code ec;
    for (auto sub : {L"themes", L"logs", L"dumps", L"bin"}) fs::create_directories(data / sub, ec);
    // Ship bundled themes without overwriting the user's edits.
    fs::path bundled = ExeDir() / L"themes";
    if (fs::exists(bundled))
        for (auto& f : fs::directory_iterator(bundled, ec))
            if (f.path().extension() == L".css" && !fs::exists(data / L"themes" / f.path().filename()))
                fs::copy_file(f.path(), data / L"themes" / f.path().filename(), ec);
    if (!fs::exists(data / L"overtone.ini")) std::ofstream(data / L"overtone.ini") << "theme=midnight\n";
}

// overtone.ini is UTF-8, shared with the core.
std::wstring FromUtf8(const std::string& s) {
    std::wstring out(MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

std::string ToUtf8(const std::wstring& s) {
    std::string out(WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

std::wstring ReadThemeName(const fs::path& data) {
    std::ifstream f(data / L"overtone.ini");
    for (std::string line; std::getline(f, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("theme=", 0) == 0) return FromUtf8(line.substr(6));
    }
    return L"midnight";
}

std::vector<DWORD> FindProcesses(const wchar_t* exe) {
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (_wcsicmp(pe.szExeFile, exe) == 0) pids.push_back(pe.th32ProcessID);
    CloseHandle(snap);
    return pids;
}

bool HasVisibleWindow(DWORD pid) {
    struct Ctx { DWORD pid; bool found; } ctx{pid, false};
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        DWORD owner = 0;
        GetWindowThreadProcessId(w, &owner);
        if (owner == c->pid && IsWindowVisible(w) && GetWindowTextLengthW(w) > 0) { c->found = true; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

DWORD FindAppleMusic() {
    auto pids = FindProcesses(ot::kAppleMusicExe);
    for (DWORD pid : pids)
        if (HasVisibleWindow(pid)) return pid;
    return pids.empty() ? 0 : pids.front();
}

DWORD LaunchAppleMusic() {
    // A library agent left over from a previous session keeps the library locked (error 9039). Let it finish.
    for (int i = 0; i < 50 && !FindProcesses(L"AMPLibraryAgent.exe").empty(); ++i) {
        if (i == 0) wprintf(L"  waiting for the previous Apple Music library agent to exit...\n");
        Sleep(200);
    }
    IApplicationActivationManager* aam = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&aam));
    if (FAILED(hr)) { wprintf(L"  cannot create activation manager: 0x%08X\n", hr); return 0; }
    DWORD pid = 0;
    hr = aam->ActivateApplication(ot::kAppleMusicAumid, nullptr, AO_NONE, &pid);
    aam->Release();
    if (FAILED(hr)) { wprintf(L"  cannot start Apple Music: 0x%08X %s\n", hr, HrText(hr).c_str()); return 0; }
    return pid;
}

fs::path FindModule(DWORD pid, const wchar_t* name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return {};
    MODULEENTRY32W me{sizeof(me)};
    fs::path found;
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me))  // prefix match: exact names still match
        if (_wcsnicmp(me.szModule, name, wcslen(name)) == 0) { found = me.szExePath; break; }
    CloseHandle(snap);
    return found;
}

// The unique name this build's core is staged under (empty when overtone_core.dll is missing).
fs::path StageName(const fs::path& data) {
    fs::path src = ExeDir() / L"overtone_core.dll";
    std::error_code ec;
    if (!fs::exists(src)) return {};
    auto stamp = fs::last_write_time(src, ec).time_since_epoch().count() ^ static_cast<long long>(fs::file_size(src, ec));
    return data / L"bin" / (L"overtone_core-" + std::to_wstring(static_cast<unsigned long long>(stamp) % 100000000ull) + L".dll");
}

// Copies the core to a unique name so a rebuilt core never collides with one Apple Music still has loaded.
fs::path StageCore(const fs::path& data) {
    fs::path src = ExeDir() / L"overtone_core.dll", dst = StageName(data);
    std::error_code ec;
    if (dst.empty()) return {};
    if (!fs::exists(dst)) fs::copy_file(src, dst, ec);
    for (auto& f : fs::directory_iterator(data / L"bin", ec))  // tidy old copies that are no longer loaded
        if (f.path() != dst) fs::remove(f.path(), ec);
    return dst;
}

HANDLE OpenCoreEvent(DWORD pid, const wchar_t* what, DWORD access) {
    return OpenEventW(access, FALSE, ot::EventName(pid, what).c_str());
}

bool IsAttached(DWORD pid) {
    HANDLE e = OpenCoreEvent(pid, ot::kEvtReady, SYNCHRONIZE);
    if (!e) return false;
    bool ready = WaitForSingleObject(e, 0) == WAIT_OBJECT_0;
    CloseHandle(e);
    return ready;
}

// The core is loaded in Apple Music (attached or detached); it stays loaded until Apple Music exits.
bool CoreLoaded(DWORD pid) {
    HANDLE e = OpenCoreEvent(pid, ot::kEvtReady, SYNCHRONIZE);
    if (e) CloseHandle(e);
    return e != nullptr;
}

bool Signal(DWORD pid, const wchar_t* what) {
    HANDLE e = OpenCoreEvent(pid, what, EVENT_MODIFY_STATE);
    if (!e) return false;
    SetEvent(e);
    CloseHandle(e);
    return true;
}

DWORD RequireAttached() {
    DWORD pid = FindAppleMusic();
    if (!pid) { wprintf(L"Apple Music is not running.\n"); return 0; }
    if (!IsAttached(pid)) { wprintf(L"Overtone is not attached to Apple Music (pid %lu). Run: overtone\n", pid); return 0; }
    return pid;
}

int CmdAttach(const fs::path& data) {
    const auto t0 = Clock::now();
    DWORD pid = FindAppleMusic();
    if (!pid) {
        wprintf(L"Starting Apple Music...\n");
        pid = LaunchAppleMusic();
        if (!pid) return 1;
    }
    // The pid from activation can be a short-lived launcher; follow whichever Apple Music shows the window.
    for (int i = 0; i < 300 && !HasVisibleWindow(pid); ++i) {
        Sleep(100);
        if (DWORD shown = FindAppleMusic(); shown && HasVisibleWindow(shown)) pid = shown;
    }

    if (IsAttached(pid)) {
        Signal(pid, ot::kEvtReload);
        wprintf(L"Already attached to Apple Music (pid %lu). Theme reloaded.\n", pid);
        // A core from another copy or an older build can't be swapped while Apple Music runs: say so.
        const fs::path loaded = FindModule(pid, L"overtone_core");
        if (!loaded.empty() && loaded.filename() != StageName(data).filename()) {
            wprintf(L"Warning: Apple Music is running an older Overtone core (%s), not this build's.\n"
                    L"Run 'overtone restart' to load this build.\n", loaded.filename().c_str());
            return 2;
        }
        return 0;
    }
    if (CoreLoaded(pid)) {  // detached earlier: the core is still there, just tell it to watch again
        Signal(pid, ot::kEvtAttach);
        for (int i = 0; i < 200 && !IsAttached(pid); ++i) Sleep(25);
        if (!IsAttached(pid)) { wprintf(L"Re-attach timed out. See %s\n", (data / L"logs" / L"core.log").c_str()); return 1; }
        wprintf(L"Re-attached to Apple Music (pid %lu) in %lld ms. Theme: %s\n", pid, MsSince(t0), ReadThemeName(data).c_str());
        return 0;
    }

    fs::path udk;
    for (int i = 0; i < 300 && udk.empty(); ++i) {  // up to 30 s on a cold start
        udk = FindModule(pid, ot::kFrameworkUdk);
        if (udk.empty()) Sleep(100);
    }
    if (udk.empty()) { wprintf(L"Apple Music (pid %lu) has not loaded WinUI yet.\n", pid); return 1; }

    fs::path core = StageCore(data);
    if (core.empty()) { wprintf(L"overtone_core.dll is missing next to overtone.exe. Run build.ps1.\n"); return 1; }

    // Use Apple Music's own build of the WinUI diagnostics entry point so both sides speak the same version.
    // Windows refuses to map binaries straight out of WindowsApps into an unpackaged process, so load a
    // private copy (it only imports system DLLs). One copy per Apple Music version.
    HMODULE lib = LoadLibraryExW(udk.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!lib) {
        std::error_code ec;
        fs::path copyDir = data / L"udk" / udk.parent_path().filename();
        fs::create_directories(copyDir, ec);
        fs::path copy = copyDir / udk.filename();
        if (!fs::exists(copy)) fs::copy_file(udk, copy, ec);
        lib = LoadLibraryExW(copy.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        udk = copy;
    }
    auto ixde = lib ? reinterpret_cast<IxdeFn>(GetProcAddress(lib, "InitializeXamlDiagnosticsEx")) : nullptr;
    if (!ixde) { wprintf(L"Cannot load InitializeXamlDiagnosticsEx from %s (error %lu)\n", udk.c_str(), GetLastError()); return 1; }

    struct Attempt { const wchar_t* endpoint; const wchar_t* diagDll; };
    const Attempt attempts[] = {
        {L"WinUIVisualDiagConnection1", nullptr},
        {L"WinUIVisualDiagConnection1", L""},
        {L"VisualDiagConnection1", nullptr},
    };
    HRESULT hr = E_FAIL;
    for (const auto& a : attempts) {
        hr = ixde(a.endpoint, pid, a.diagDll, core.c_str(), ot::kTapClsid, data.c_str());
        if (SUCCEEDED(hr)) break;
        wprintf(L"  %s: 0x%08X %s\n", a.endpoint, hr, HrText(hr).c_str());
    }
    if (FAILED(hr)) { wprintf(L"Attach failed.\n"); return 1; }

    for (int i = 0; i < 200 && !IsAttached(pid); ++i) Sleep(50);
    if (!IsAttached(pid)) {
        wprintf(L"Core was handed to Apple Music but did not report ready. See %s\n", (data / L"logs" / L"core.log").c_str());
        return 1;
    }
    wprintf(L"Attached to Apple Music (pid %lu) in %lld ms. Theme: %s\n", pid, MsSince(t0), ReadThemeName(data).c_str());
    return 0;
}

int CmdDetach() {
    DWORD pid = FindAppleMusic();
    if (!pid || !IsAttached(pid)) { wprintf(L"Overtone is not attached.\n"); return 0; }
    const auto t0 = Clock::now();
    Signal(pid, ot::kEvtDetach);
    for (int i = 0; i < 200 && IsAttached(pid); ++i) Sleep(25);
    if (IsAttached(pid)) { wprintf(L"Detach timed out.\n"); return 1; }
    wprintf(L"Detached in %lld ms. Apple Music is back to its own look; run 'overtone' to re-attach.\n", MsSince(t0));
    return 0;
}

// Closes Apple Music gracefully (never kills it: that risks its library) and starts it again with Overtone.
// Closes Apple Music gracefully (never kills it: that risks its library). True when it is gone.
bool CloseAppleMusic() {
    DWORD pid = FindAppleMusic();
    if (!pid) return true;
    wprintf(L"Closing Apple Music (pid %lu)...\n", pid);
    HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, pid);
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        DWORD owner = 0;
        GetWindowThreadProcessId(w, &owner);
        if (owner == static_cast<DWORD>(lp) && IsWindowVisible(w)) PostMessageW(w, WM_CLOSE, 0, 0);
        return TRUE;
    }, static_cast<LPARAM>(pid));
    bool exited = proc && WaitForSingleObject(proc, 15000) == WAIT_OBJECT_0;
    if (proc) CloseHandle(proc);
    if (!exited) wprintf(L"Apple Music did not close. Quit it yourself, then try again.\n");
    return exited;
}

int CmdRestart(const fs::path& data) {
    if (!CloseAppleMusic()) return 1;
    return CmdAttach(data);
}

// Everything back to stock: detach, close Apple Music (the only way to unload the core), delete the staged
// core copies, and reopen Apple Music without Overtone.
int CmdClean(const fs::path& data) {
    if (DWORD pid = FindAppleMusic(); pid && IsAttached(pid)) CmdDetach();
    if (!CloseAppleMusic()) return 1;
    std::error_code ec;
    size_t removed = 0;
    for (auto& f : fs::directory_iterator(data / L"bin", ec)) removed += fs::remove(f.path(), ec) ? 1 : 0;
    wprintf(L"Removed %zu staged core cop%s.\n", removed, removed == 1 ? L"y" : L"ies");
    if (!LaunchAppleMusic()) return 1;
    wprintf(L"Apple Music is running without Overtone.\n");
    return 0;
}

int CmdDump(const fs::path& data) {
    DWORD pid = RequireAttached();
    if (!pid) return 1;
    HANDLE done = OpenCoreEvent(pid, ot::kEvtDumped, SYNCHRONIZE);
    Signal(pid, ot::kEvtDump);
    bool ok = done && WaitForSingleObject(done, 10000) == WAIT_OBJECT_0;
    if (done) CloseHandle(done);
    if (!ok) { wprintf(L"Dump timed out.\n"); return 1; }
    fs::path p = data / L"dumps" / L"tree.txt";
    std::ifstream f(p);
    size_t lines = 0;
    for (std::string s; std::getline(f, s);) ++lines;
    wprintf(L"Wrote %zu elements to %s\n", lines, p.c_str());
    return 0;
}

int CmdTheme(const fs::path& data, const std::wstring& name) {
    if (name != L"none" && !fs::exists(data / L"themes" / (name + L".css"))) {
        wprintf(L"No theme named '%s'. Run: overtone themes\n", name.c_str());
        return 1;
    }
    std::ofstream(data / L"overtone.ini", std::ios::trunc | std::ios::binary) << "theme=" << ToUtf8(name) << "\n";
    DWORD pid = FindAppleMusic();  // the core's file watcher applies it
    wprintf(L"Theme set to '%s'%s\n", name.c_str(), pid && IsAttached(pid) ? L" (applied live)" : L"");
    return 0;
}

int CmdThemes(const fs::path& data) {
    std::wstring active = ReadThemeName(data);
    std::error_code ec;
    for (auto& f : fs::directory_iterator(data / L"themes", ec))
        if (f.path().extension() == L".css")
            wprintf(L"%s %s\n", f.path().stem() == active ? L"*" : L" ", f.path().stem().c_str());
    wprintf(L"%s none\n", active == L"none" ? L"*" : L" ");
    return 0;
}

int CmdStatus(const fs::path& data) {
    DWORD pid = FindAppleMusic();
    wprintf(L"Apple Music: %s\n", pid ? (L"running, pid " + std::to_wstring(pid)).c_str() : L"not running");
    wprintf(L"Overtone:    %s\n", !pid ? L"not attached" : IsAttached(pid) ? L"attached" : CoreLoaded(pid) ? L"detached" : L"not attached");
    if (const fs::path loaded = pid ? FindModule(pid, L"overtone_core") : fs::path(); !loaded.empty())
        wprintf(L"Core:        %s (%s)\n", loaded.filename().c_str(),
                loaded.filename() == StageName(data).filename() ? L"this build" : L"OLDER than this build: run overtone restart");
    wprintf(L"Theme:       %s\n", ReadThemeName(data).c_str());
    wprintf(L"Folder:      %s\n", data.c_str());
    return 0;
}

void Usage() {
    wprintf(L"overtone              attach to Apple Music (starts it if needed)\n"
            L"overtone detach       undo everything Overtone changed and stop\n"
            L"overtone restart      close and reopen Apple Music, then attach (loads a rebuilt core)\n"
            L"overtone clean        detach, close Apple Music, remove the core, reopen it without Overtone\n"
            L"overtone dump         write the live UI tree to dumps\\tree.txt\n"
            L"overtone reload       re-apply the active theme\n"
            L"overtone restore      remove the theme's changes (until next reload)\n"
            L"overtone theme NAME   switch theme live\n"
            L"overtone page         open the Themes page\n"
            L"overtone smartshuffle toggle Smart Shuffle\n"
            L"overtone selftest     run diagnostics into logs\\core.log\n"
            L"overtone themes       list themes\n"
            L"overtone status       show status\n"
            L"overtone folder       open the Overtone folder\n");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const fs::path data = DataDir();
    if (data.empty()) { wprintf(L"Cannot find the Documents folder.\n"); return 1; }
    EnsureDataDir(data);

    const std::wstring cmd = argc > 1 ? argv[1] : L"attach";
    int rc = 0;
    if (cmd == L"attach" || cmd == L"launch") rc = CmdAttach(data);
    else if (cmd == L"detach") rc = CmdDetach();
    else if (cmd == L"smartshuffle") { DWORD pid = RequireAttached(); rc = pid && Signal(pid, ot::kEvtSmartShuffle) ? (wprintf(L"Toggled Smart Shuffle.\n"), 0) : 1; }
    else if (cmd == L"page") { DWORD pid = RequireAttached(); rc = pid && Signal(pid, ot::kEvtPage) ? (wprintf(L"Opened the Themes page.\n"), 0) : 1; }
    else if (cmd == L"selftest") { DWORD pid = RequireAttached(); rc = pid && Signal(pid, ot::kEvtSelfTest) ? (wprintf(L"Self test started; see logs\\core.log\n"), 0) : 1; }
    else if (cmd == L"restart") rc = CmdRestart(data);
    else if (cmd == L"clean") rc = CmdClean(data);
    else if (cmd == L"dump") rc = CmdDump(data);
    else if (cmd == L"reload") { DWORD pid = RequireAttached(); rc = pid && Signal(pid, ot::kEvtReload) ? (wprintf(L"Reloaded.\n"), 0) : 1; }
    else if (cmd == L"restore") { DWORD pid = RequireAttached(); rc = pid && Signal(pid, ot::kEvtRestore) ? (wprintf(L"Restored Apple Music's own look.\n"), 0) : 1; }
    else if (cmd == L"theme" && argc > 2) rc = CmdTheme(data, argv[2]);
    else if (cmd == L"themes") rc = CmdThemes(data);
    else if (cmd == L"status") rc = CmdStatus(data);
    else if (cmd == L"folder") ShellExecuteW(nullptr, L"open", data.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    else { Usage(); rc = cmd == L"help" || cmd == L"-h" || cmd == L"--help" ? 0 : 1; }
    CoUninitialize();
    return rc;
}
