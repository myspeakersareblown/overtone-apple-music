// Overtone: shared constants between the CLI (overtone.exe) and the core (overtone_core.dll).
#pragma once
#include <windows.h>
#include <shellapi.h>
#include <string>

namespace ot {

// COM class id of the core's XAML Diagnostics "TAP" object.
// {6F2D8C41-3B7E-4A95-9C1D-E84B20F7A513}
inline constexpr CLSID kTapClsid = {0x6f2d8c41, 0x3b7e, 0x4a95, {0x9c, 0x1d, 0xe8, 0x4b, 0x20, 0xf7, 0xa5, 0x13}};

inline constexpr wchar_t kAppleMusicAumid[] = L"AppleInc.AppleMusicWin_nzyj5cx40ttqa!App";
inline constexpr wchar_t kAppleMusicExe[] = L"AppleMusic.exe";
inline constexpr wchar_t kFrameworkUdk[] = L"Microsoft.Internal.FrameworkUdk.dll";

// Named events the core creates inside Apple Music; the CLI signals them.
inline constexpr wchar_t kEvtReady[] = L"ready";      // manual-reset, set once the visual tree is hooked
inline constexpr wchar_t kEvtReload[] = L"reload";    // re-read the theme and re-apply it
inline constexpr wchar_t kEvtRestore[] = L"restore";  // clear everything Overtone set
inline constexpr wchar_t kEvtDump[] = L"dump";        // write the live visual tree to dumps\tree.txt
inline constexpr wchar_t kEvtDumped[] = L"dumped";    // set by the core when the dump is written
inline constexpr wchar_t kEvtDetach[] = L"detach";    // undo everything and stop watching the UI
inline constexpr wchar_t kEvtAttach[] = L"attach";    // start watching again after a detach
inline constexpr wchar_t kEvtSelfTest[] = L"selftest"; // run the property round-trip self test (logs only)
inline constexpr wchar_t kEvtPage[] = L"page";         // open the Themes page
inline constexpr wchar_t kEvtSmartShuffle[] = L"smartshuffle";  // toggle Smart Shuffle

inline std::wstring EventName(DWORD pid, const wchar_t* what) {
    return L"Local\\Overtone." + std::to_wstring(pid) + L"." + what;
}

// The background helper ("Start with Apple Music", overtone.ini auto-start=1).
inline constexpr wchar_t kHelperMutex[] = L"Local\\Overtone.helper";     // held while it runs
inline constexpr wchar_t kHelperStop[] = L"Local\\Overtone.helper.stop";  // makes it exit

// Started through Explorer: a program started from inside Apple Music would share its private registry, and the
// helper's sign-in entry would never reach Windows.
inline void StartHelper(const std::wstring& dataDir) {
    const std::wstring exe = L"\"" + dataDir + L"\\helper\\overtone-helper.exe\"";
    ShellExecuteW(nullptr, nullptr, L"explorer.exe", exe.c_str(), nullptr, SW_SHOWNORMAL);
}

inline void StopHelper() {
    if (HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, kHelperStop)) {
        SetEvent(e);
        CloseHandle(e);
    }
}

}  // namespace ot
