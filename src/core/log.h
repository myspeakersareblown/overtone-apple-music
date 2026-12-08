// Tiny thread-safe UTF-8 file logger for the core.
#pragma once
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <share.h>
#include <string>

namespace ot::log {

inline std::mutex& Lock() { static std::mutex m; return m; }
inline FILE*& File() { static FILE* f = nullptr; return f; }

inline void Open(const std::wstring& path) {
    std::lock_guard g(Lock());
    if (File()) return;
    WIN32_FILE_ATTRIBUTE_DATA info{};
    const bool big = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) && (info.nFileSizeHigh || info.nFileSizeLow > (2u << 20));
    File() = _wfsopen(path.c_str(), big ? L"w, ccs=UTF-8" : L"a, ccs=UTF-8", _SH_DENYNO);  // readable while Apple Music runs
}

inline void Write(const wchar_t* fmt, ...) {
    wchar_t msg[2048];
    va_list args;
    va_start(args, fmt);
    _vsnwprintf_s(msg, _TRUNCATE, fmt, args);
    va_end(args);

    SYSTEMTIME t;
    GetLocalTime(&t);
    std::lock_guard g(Lock());
    if (!File()) return;
    fwprintf(File(), L"[%02u:%02u:%02u.%03u] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, msg);
    fflush(File());
}

}  // namespace ot::log
