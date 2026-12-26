// Discord status over Discord's local IPC pipe (\\.\pipe\discord-ipc-N): a handshake frame with the application
// id, then SET_ACTIVITY frames. Every frame is a little-endian {opcode, length} header and a JSON body.
// The pipe is used only on one background thread of its own, so Apple Music never waits on Discord.
#include "pch.h"

#include "discord.h"
#include "log.h"

#include <condition_variable>
#include <map>
#include <winhttp.h>

using ot::log::Write;

namespace {

// The Discord application whose name the status shows ("Listening to <name>"), from the Discord Developer Portal.
constexpr const char* kClientId = "1581384449038352488";

struct Wanted {
    std::wstring title, artist, album, catalogId;
    int64_t start = 0, end = 0;  // unix milliseconds; end 0 = unknown length
    std::string cover;           // https address of the song's cover, filled in on the background thread
};

struct Shared {
    std::mutex lock;
    std::condition_variable wake;
    Wanted wanted;
    uint64_t version = 0;  // bumped by every change worth sending
    bool started = false;
};
Shared& s = *new Shared();  // never destroyed: its thread runs until Apple Music exits

std::string Utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

bool WriteFrame(HANDLE pipe, uint32_t op, const std::string& json) {
    const uint32_t length = static_cast<uint32_t>(json.size());
    std::string frame(8 + json.size(), '\0');
    memcpy(frame.data(), &op, 4);
    memcpy(frame.data() + 4, &length, 4);
    memcpy(frame.data() + 8, json.data(), json.size());
    DWORD written = 0;
    return WriteFile(pipe, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr) && written == frame.size();
}

// Reads one reply and drops it; false when the pipe failed or Discord closed the connection (opcode 2).
bool ReadFrame(HANDLE pipe) {
    uint32_t head[2] = {};
    DWORD got = 0;
    if (!ReadFile(pipe, head, 8, &got, nullptr) || got != 8 || head[1] > (1u << 20)) return false;
    std::string body(head[1], '\0');
    for (DWORD total = 0; total < head[1]; total += got)
        if (!ReadFile(pipe, body.data() + total, head[1] - total, &got, nullptr) || got == 0) return false;
    return head[0] != 2;
}

HANDLE Connect() {
    for (int i = 0; i < 10; ++i) {
        wchar_t name[64];
        swprintf_s(name, L"\\\\.\\pipe\\discord-ipc-%d", i);
        HANDLE pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) continue;
        if (WriteFrame(pipe, 0, std::string("{\"v\":1,\"client_id\":\"") + kClientId + "\"}") && ReadFrame(pipe)) {
            Write(L"discord: connected");
            return pipe;
        }
        CloseHandle(pipe);
    }
    return INVALID_HANDLE_VALUE;
}

// Discord wants 2 to 128 characters in each text field.
std::wstring Field(std::wstring text) {
    if (text.size() > 128) text = text.substr(0, 127) + L"…";
    while (text.size() < 2) text += L' ';
    return text;
}

// ---- the song's cover: Apple Music only knows its covers by an internal address Discord can't load, so the
// cover comes from Apple's public iTunes Search service, looked up by title and artist (only while this is on).

std::string UrlEncode(const std::wstring& text) {
    std::string out;
    for (unsigned char c : Utf8(text)) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
        else if (c == ' ') out += '+';
        else {
            char hex[4];
            sprintf_s(hex, "%%%02X", c);
            out += hex;
        }
    }
    return out;
}

// The first result's artworkUrl100, asked for at 512 pixels; "" if there is none.
std::string CoverFromReply(const std::string& reply) {
    const std::string key = "\"artworkUrl100\":\"";
    const size_t at = reply.find(key);
    if (at == std::string::npos) return {};
    const size_t from = at + key.size(), to = reply.find('"', from);
    if (to == std::string::npos) return {};
    std::string url = reply.substr(from, to - from);
    for (size_t i; (i = url.find("\\/")) != std::string::npos;) url.erase(i, 1);  // JSON may escape "/"
    if (const size_t size = url.rfind("100x100"); size != std::string::npos) url.replace(size, 7, "512x512");
    if (url.rfind("https://", 0) != 0 || url.find_first_of("\"\\") != std::string::npos) return {};
    return url;
}

std::string HttpsGet(const wchar_t* host, const std::wstring& path) {
    std::string body;
    HINTERNET session = WinHttpOpen(L"Overtone", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    HINTERNET connection = session ? WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE) : nullptr;
    if (request) {
        WinHttpSetTimeouts(request, 5000, 5000, 5000, 5000);
        if (WinHttpSendRequest(request, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr)) {
            char chunk[8192];
            for (DWORD got = 0; WinHttpReadData(request, chunk, sizeof chunk, &got) && got && body.size() < (1 << 20);)
                body.append(chunk, got);
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
    return body;
}

std::string Search(const wchar_t* entity, const std::wstring& term) {
    const std::wstring path = std::wstring(L"/search?media=music&limit=1&entity=") + entity + L"&term=" + ot::discord::Widen(UrlEncode(term));
    return CoverFromReply(HttpsGet(L"itunes.apple.com", path));
}

// The exact release Apple Music is playing (by its catalogue id); else a search for the song, its album, then any
// album by the artist.
std::string Cover(const std::wstring& title, const std::wstring& artist, const std::wstring& album, const std::wstring& catalogId) {
    static auto& cache = *new std::map<std::wstring, std::string>();  // background thread only
    const std::wstring key = catalogId + L"\n" + artist + L"\n" + album + L"\n" + title;
    if (auto found = cache.find(key); found != cache.end()) return found->second;
    std::string url;
    if (!catalogId.empty() && catalogId.find_first_not_of(L"0123456789") == std::wstring::npos)
        url = CoverFromReply(HttpsGet(L"itunes.apple.com", L"/lookup?id=" + catalogId));
    if (url.empty()) url = Search(L"song", artist + L" " + title);
    if (url.empty() && !album.empty()) url = Search(L"album", artist + L" " + album);
    if (url.empty() && !artist.empty()) url = Search(L"album", artist);
    if (cache.size() > 500) cache.clear();
    cache[key] = url;
    return url;
}

std::string ActivityJson(const Wanted& w) {
    std::string activity = "null";
    if (!w.title.empty()) {
        activity = "{\"type\":2,\"status_display_type\":2,\"details\":" + ot::discord::Json(Field(w.title));  // 2: the short status reads "Listening to <song>", not the app's name
        if (!w.artist.empty()) activity += ",\"state\":" + ot::discord::Json(Field(L"by " + w.artist));  // the line under the song
        activity += ",\"timestamps\":{\"start\":" + std::to_string(w.start);
        if (w.end > w.start) activity += ",\"end\":" + std::to_string(w.end);
        activity += "}";
        if (!w.cover.empty())  // the cover address is checked: no quotes or backslashes
            activity += ",\"assets\":{\"large_image\":\"" + w.cover + "\"}";  // checked: no quotes or backslashes
        activity += "}";
    }
    return "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(GetCurrentProcessId()) + ",\"activity\":" + activity +
           "},\"nonce\":\"" + std::to_string(GetTickCount64()) + "\"}";
}

void Run() {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    uint64_t sent = 0;
    for (;;) {
        Wanted w;
        uint64_t version = 0;
        {
            std::unique_lock g(s.lock);
            s.wake.wait(g, [&] { return s.version != sent; });
            w = s.wanted;
            version = s.version;
        }
        if (pipe == INVALID_HANDLE_VALUE) {
            if (w.title.empty()) {  // nothing shown, so nothing to clear
                sent = version;
                continue;
            }
            pipe = Connect();
            if (pipe == INVALID_HANDLE_VALUE) {  // Discord isn't running: look again in a while
                std::this_thread::sleep_for(std::chrono::seconds(15));
                continue;
            }
        }
        if (!w.title.empty()) w.cover = Cover(w.title, w.artist, w.album, w.catalogId);
        if (WriteFrame(pipe, 1, ActivityJson(w)) && ReadFrame(pipe)) {
            sent = version;
        } else {  // Discord closed: reconnect on the next round
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
    }
}

void Want(Wanted w) {
    if (!*kClientId) {
        static bool told = false;
        if (!told) told = true, Write(L"discord: no application id built in; status is off");
        return;
    }
    std::lock_guard g(s.lock);
    const Wanted& had = s.wanted;
    // a new song, a pause or play, or a seek (the start time moves): anything else is the same status
    if (w.title == had.title && w.artist == had.artist && std::llabs(w.start - had.start) < 2000 && (w.end == 0) == (had.end == 0)) return;
    if (!w.title.empty() && w.title != s.wanted.title) Write(L"discord: '%s' by '%s' (catalogue id '%s')", w.title.c_str(), w.artist.c_str(), w.catalogId.c_str());
    s.wanted = std::move(w);
    ++s.version;
    if (!s.started) {
        s.started = true;
        std::thread(Run).detach();
    }
    s.wake.notify_one();
}

}  // namespace

namespace ot::discord {

std::wstring Widen(const std::string& ascii) { return std::wstring(ascii.begin(), ascii.end()); }

std::string Json(const std::wstring& text) {
    std::string out = "\"";
    for (unsigned char c : Utf8(text)) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char hex[8];
                    sprintf_s(hex, "\\u%04x", c);
                    out += hex;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out + "\"";
}

bool SelfCheck() {
    return Json(L"a\"b\\c\n\x01") == "\"a\\\"b\\\\c\\n\\u0001\"" && Json(L"é") == "\"\xC3\xA9\"" && Field(L"x") == L"x " &&
           ActivityJson({}).find("\"activity\":null") != std::string::npos && UrlEncode(L"a b/\u00E9") == "a+b%2F%C3%A9" &&
           CoverFromReply("{\"artworkUrl100\":\"https:\\/\\/x.com\\/a\\/100x100bb.jpg\"}") == "https://x.com/a/512x512bb.jpg" &&
           CoverFromReply("{}").empty();
}

void Show(const std::wstring& title, const std::wstring& artist, const std::wstring& album, const std::wstring& catalogId,
          int64_t positionMs, int64_t durationMs) {
    if (title.empty()) return Clear();
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    Wanted w{title, artist, album, catalogId, now - positionMs, 0};
    if (durationMs > 0) w.end = w.start + durationMs;
    Want(std::move(w));
}

void Clear() {
    Want({});
}

}  // namespace ot::discord
