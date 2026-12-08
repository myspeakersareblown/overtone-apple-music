// Floating lyrics and genre-matched equalizer, on Apple Music's own player API (AMP.Services):
//   - lyrics: NowPlayingItem.LyricsInfo -> LyricsSongInfo.LinesAtTime(CurrentPosition) gives the line being sung;
//     the window is a WinUI window of our own on Apple Music's UI thread, always on top, draggable anywhere.
//   - genre EQ: on each new song, Apple's equalizer switches to the built-in preset named after its genre.
#include "pch.h"

#include "core.h"
#include "extras.h"
#include "log.h"

namespace amp = winrt::AMP::Services;
namespace ampm = winrt::AMP::Services::CommonModels;
namespace wf = winrt::Windows::Foundation;
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace mud = winrt::Microsoft::UI::Dispatching;
namespace muw = winrt::Microsoft::UI::Windowing;
using ot::log::Write;

namespace {

struct Line {
    int64_t start = 0, end = 0;  // milliseconds
    std::wstring text;
};

struct State {
    mud::DispatcherQueue dispatcher{nullptr};
    mud::DispatcherQueueTimer timer{nullptr};  // 5 ticks a second while either feature is on
    int ticks = 0;

    bool lyrics = false;
    mux::Window window{nullptr};
    muxc::TextBlock line1{nullptr}, line2{nullptr};
    uint64_t song = 0;
    std::vector<Line> lines;  // this song's timed lines, from its TTML
    bool loaded = false;
    bool requested = false;  // asked Apple to load this song's lyrics
    bool visible = false;    // the window hides while there are no synced lyrics
    std::wstring shown1, shown2;
    mux::Media::Brush lookBackground{nullptr}, lookText{nullptr};  // the active theme's (SetLyricsLook)

    bool genreEq = false;
    std::wstring genre;           // the genre the equalizer was last set for
    bool saved = false;           // the user's own equalizer setting, put back when genre EQ turns off
    uint64_t originalPreset = 0;
    bool originalEnabled = false;
};
// Never destroyed: it holds Apple Music and XAML objects, which must not be released while the process exits.
State& g = *new State();

void Fail(const wchar_t* what, winrt::hresult_error const& e) {
    Write(L"%s failed: 0x%08X %s", what, static_cast<unsigned>(e.code()), e.message().c_str());
}

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

// ---------------------------------------------------------------- floating lyrics

constexpr int kWidth = 900, kHeight = 124;

void SetLines(const std::wstring& a, const std::wstring& b) {
    if (!g.line1 || (a == g.shown1 && b == g.shown2)) return;
    g.shown1 = a;
    g.shown2 = b;
    g.line1.Text(a);
    g.line2.Text(b);
}

void StyleWindow() {
    if (!g.window || !g.line1) return;
    if (auto root = g.window.Content().try_as<muxc::Panel>())
        root.Background(g.lookBackground ? g.lookBackground : mux::Media::SolidColorBrush(winrt::Windows::UI::Color{0, 0, 0, 0}));
    auto text = g.lookText ? g.lookText : mux::Media::SolidColorBrush(winrt::Windows::UI::Color{255, 255, 255, 255});
    g.line1.Foreground(text);
    g.line2.Foreground(text);
}

void CloseWindow() {
    if (!g.window) return;
    auto window = g.window;
    g.window = nullptr;
    g.line1 = g.line2 = nullptr;
    g.shown1.clear();
    g.shown2.clear();
    try {
        window.Close();
    } catch (...) {
    }
}

void OpenWindow() {
    if (g.window) return;
    auto root = mux::Markup::XamlReader::Load(
                    L"<Grid xmlns=\"http://schemas.microsoft.com/winfx/2006/xaml/presentation\" "
                    L"xmlns:x=\"http://schemas.microsoft.com/winfx/2006/xaml\" x:Name=\"OvertoneLyrics\" Background=\"Transparent\" Padding=\"28,8\">"
                    L"<StackPanel VerticalAlignment=\"Center\" Spacing=\"2\">"
                    L"<TextBlock x:Name=\"OvertoneLyric\" FontSize=\"26\" FontWeight=\"SemiBold\" TextAlignment=\"Center\" "
                    L"TextTrimming=\"CharacterEllipsis\" Foreground=\"#FFFFFFFF\"/>"
                    L"<TextBlock x:Name=\"OvertoneLyricNext\" FontSize=\"16\" Opacity=\"0.55\" TextAlignment=\"Center\" "
                    L"TextTrimming=\"CharacterEllipsis\" Foreground=\"#FFFFFFFF\"/>"
                    L"</StackPanel></Grid>")
                    .as<muxc::Grid>();
    mux::Window window;
    window.Content(root);
    window.SystemBackdrop(mux::Media::DesktopAcrylicBackdrop());
    window.ExtendsContentIntoTitleBar(true);
    window.SetTitleBar(root);  // the whole window is a handle to drag it anywhere
    auto app = window.AppWindow();
    app.Title(L"Overtone lyrics");
    app.IsShownInSwitchers(false);
    auto presenter = muw::OverlappedPresenter::Create();
    presenter.IsAlwaysOnTop(true);
    presenter.IsResizable(false);
    presenter.IsMaximizable(false);
    presenter.IsMinimizable(false);
    presenter.SetBorderAndTitleBar(true, false);
    app.SetPresenter(presenter);
    const auto work = muw::DisplayArea::GetFromWindowId(app.Id(), muw::DisplayAreaFallback::Primary).WorkArea();
    app.MoveAndResize({work.X + (work.Width - kWidth) / 2, work.Y + work.Height - kHeight - 48, kWidth, kHeight});
    // Closed by Alt+F4 or by Apple Music exiting: forget the window only. The saved setting stays (Apple Music
    // closes every window on exit), and the Settings switch reopens it.
    window.Closed([](auto&&, auto&&) {
        g.window = nullptr;
        g.line1 = g.line2 = nullptr;
    });
    g.line1 = root.FindName(L"OvertoneLyric").as<muxc::TextBlock>();
    g.line2 = root.FindName(L"OvertoneLyricNext").as<muxc::TextBlock>();
    g.window = window;
    StyleWindow();
    g.visible = false;  // shown by the first tick that has synced lyrics
}

// TTML clock values: "12.345", "1:02.345", "0:01:02.345" or "12.3s". Returns milliseconds, -1 if unreadable.
int64_t ParseClock(std::wstring v) {
    if (!v.empty() && v.back() == L's') v.pop_back();
    if (v.empty()) return -1;
    double total = 0;
    size_t from = 0;
    for (;;) {
        const size_t colon = v.find(L':', from);
        wchar_t* end = nullptr;
        const std::wstring part = v.substr(from, colon == std::wstring::npos ? std::wstring::npos : colon - from);
        const double x = wcstod(part.c_str(), &end);
        if (part.empty() || *end) return -1;
        total = total * 60 + x;
        if (colon == std::wstring::npos) break;
        from = colon + 1;
    }
    return static_cast<int64_t>(total * 1000 + 0.5);
}

std::wstring Attribute(const std::wstring& tag, const wchar_t* name) {
    const std::wstring key = std::wstring(L" ") + name + L"=\"";
    const size_t at = tag.find(key);
    if (at == std::wstring::npos) return {};
    const size_t from = at + key.size(), to = tag.find(L'"', from);
    return to == std::wstring::npos ? std::wstring() : tag.substr(from, to - from);
}

// Text inside a <p>: tags dropped (word timing spans, <br/>), entities decoded, whitespace collapsed.
std::wstring PlainText(const std::wstring& xml) {
    std::wstring out;
    for (size_t i = 0; i < xml.size(); ++i) {
        wchar_t c = xml[i];
        if (c == L'<') {
            const size_t close = xml.find(L'>', i);
            if (close == std::wstring::npos) break;
            if (xml.compare(i, 3, L"<br") == 0) out += L' ';
            i = close;
            continue;
        }
        if (c == L'&') {
            static const std::pair<const wchar_t*, wchar_t> entities[] = {
                {L"&amp;", L'&'}, {L"&lt;", L'<'}, {L"&gt;", L'>'}, {L"&quot;", L'"'}, {L"&apos;", L'\''}, {L"&#39;", L'\''}};
            for (auto& [name, ch] : entities)
                if (xml.compare(i, wcslen(name), name) == 0) {
                    c = ch;
                    i += wcslen(name) - 1;
                    break;
                }
        }
        if (iswspace(c)) {
            if (!out.empty() && out.back() != L' ') out += L' ';
        } else {
            out += c;
        }
    }
    while (!out.empty() && out.back() == L' ') out.pop_back();
    return out;
}

// The timed lines of a TTML lyrics document: every <p begin=".." end="..">.
std::vector<Line> ParseTtml(const std::wstring& ttml) {
    std::vector<Line> lines;
    for (size_t at = ttml.find(L"<p "); at != std::wstring::npos; at = ttml.find(L"<p ", at + 1)) {
        const size_t tagEnd = ttml.find(L'>', at), close = ttml.find(L"</p>", at);
        if (tagEnd == std::wstring::npos || close == std::wstring::npos || close < tagEnd) break;
        const std::wstring tag = ttml.substr(at, tagEnd - at);
        Line line{ParseClock(Attribute(tag, L"begin")), ParseClock(Attribute(tag, L"end")),
                  PlainText(ttml.substr(tagEnd + 1, close - tagEnd - 1))};
        if (line.start >= 0 && line.end > line.start && !line.text.empty()) lines.push_back(std::move(line));
    }
    return lines;
}

// Shows the window only while there are synced lyrics, without taking focus from Apple Music.
void ShowWindow(bool show) {
    if (!g.window || show == g.visible) return;
    g.visible = show;
    auto app = g.window.AppWindow();
    if (show) app.Show(false);
    else app.Hide();
}

void TickLyrics() {
    if (!g.window) return;
    auto player = amp::Player::Current();
    auto now = player ? player.NowPlayingItem() : nullptr;
    if (!now) return ShowWindow(false);
    if (const uint64_t id = now.PlayQueueItemID(); id != g.song) {
        g.song = id;
        g.lines.clear();
        g.loaded = false;
        g.requested = false;
    }
    if (!g.loaded) {
        auto lyrics = now.LyricsInfo();
        if (lyrics && lyrics.HaveLyrics()) {
            g.lines = ParseTtml(std::wstring(lyrics.GetTTML()));
            g.loaded = true;
            Write(L"floating lyrics: %zu timed line(s) for '%s'", g.lines.size(), now.Name().c_str());
        } else if (!g.requested) {
            g.requested = true;
            player.GetNowPlayingLyricsAsync(ampm::LyricsSource::Any);  // fills NowPlayingItem.LyricsInfo
        }
    }
    if (g.lines.empty()) return ShowWindow(false);  // no synced lyrics for this song
    const int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.CurrentPosition()).count();
    // the line that started last stays up through the gap before the next one, like Apple's own lyrics pane
    std::wstring current, next;
    for (auto const& line : g.lines) {
        if (line.start <= ms) current = line.text;
        else {
            next = line.text;
            break;
        }
    }
    SetLines(current.empty() ? L"♪" : current, next);
    ShowWindow(true);
}

// ---------------------------------------------------------------- genre equalizer

// Finds Apple's built-in preset by name and makes it the active, enabled equalizer setting.
void UsePreset(const std::wstring& name) {
    auto player = amp::Player::Current();
    if (!player) return;
    player.GetEQPresetsAsync().Completed([name](auto const& op, wf::AsyncStatus status) {
        if (status != wf::AsyncStatus::Completed || !g.dispatcher) return;
        g.dispatcher.TryEnqueue([op, name] {
            try {
                auto player = amp::Player::Current();
                if (!player || !g.genreEq) return;
                for (auto const& preset : op.GetResults()) {
                    if (_wcsicmp(preset.Name().c_str(), name.c_str()) != 0) continue;
                    player.SetCurrentEQPresetAsync(preset.PersistentID());
                    player.SetCurrentEQPresetEnabledAsync(preset.PersistentID(), true);
                    Write(L"genre EQ: %s", name.c_str());
                    return;
                }
            } catch (winrt::hresult_error const& e) {
                Fail(L"genre EQ", e);
            } catch (...) {
            }
        });
    });
}

void TickGenre() {
    auto player = amp::Player::Current();
    auto now = player ? player.NowPlayingItem() : nullptr;
    if (!now) return;
    const std::wstring genre(now.Genre());
    if (genre == g.genre) return;
    g.genre = genre;
    UsePreset(ot::extras::PresetForGenre(genre));
}

void SaveUserEq() {
    if (g.saved) return;
    auto player = amp::Player::Current();
    if (!player) return;
    g.saved = true;
    player.GetCurrentEQPresetAsync().Completed([](auto const& op, wf::AsyncStatus status) {
        if (status == wf::AsyncStatus::Completed) g.originalPreset = op.GetResults();
    });
    player.GetEQEnabledAsync().Completed([](auto const& op, wf::AsyncStatus status) {
        if (status == wf::AsyncStatus::Completed) g.originalEnabled = op.GetResults();
    });
}

void RestoreUserEq() {
    if (!g.saved) return;
    g.saved = false;
    g.genre.clear();
    auto player = amp::Player::Current();
    if (!player || !g.originalPreset) return;
    player.SetCurrentEQPresetAsync(g.originalPreset);
    player.SetCurrentEQPresetEnabledAsync(g.originalPreset, g.originalEnabled);
    Write(L"genre EQ: your own equalizer setting is back");
}

// ---------------------------------------------------------------- the shared timer

void UpdateTimer() {
    const bool want = g.lyrics || g.genreEq;
    if (want && !g.timer && g.dispatcher) {
        g.timer = g.dispatcher.CreateTimer();
        g.timer.Interval(std::chrono::milliseconds(200));
        g.timer.Tick([](auto&&, auto&&) {
            try {
                if (g.lyrics) TickLyrics();
                if (g.genreEq && ++g.ticks % 5 == 0) TickGenre();
            } catch (winrt::hresult_error const& e) {
                Fail(L"extras", e);
            } catch (...) {
            }
        });
    }
    if (!g.timer) return;
    if (want) g.timer.Start();
    else g.timer.Stop();
}

}  // namespace

namespace ot::extras {

std::wstring PresetForGenre(const std::wstring& genre) {
    const std::wstring s = Lower(genre);
    auto has = [&](const wchar_t* word) { return s.find(word) != std::wstring::npos; };
    if (has(L"hip-hop") || has(L"hip hop") || has(L"rap") || has(L"trap") || has(L"drill")) return L"Hip-Hop";
    if (has(L"r&b") || has(L"soul") || has(L"funk")) return L"R&B";
    if (has(L"rock") || has(L"metal") || has(L"alternative") || has(L"punk") || has(L"grunge") || has(L"indie")) return L"Rock";
    if (has(L"dance") || has(L"house") || has(L"edm") || has(L"disco")) return L"Dance";
    if (has(L"electronic") || has(L"techno") || has(L"trance") || has(L"dubstep")) return L"Electronic";
    if (has(L"jazz") || has(L"blues")) return L"Jazz";
    if (has(L"classical") || has(L"opera") || has(L"soundtrack") || has(L"score")) return L"Classical";
    if (has(L"latin") || has(L"reggaeton") || has(L"urbano") || has(L"salsa")) return L"Latin";
    if (has(L"acoustic") || has(L"folk") || has(L"country") || has(L"singer")) return L"Acoustic";
    if (has(L"lounge") || has(L"chill") || has(L"ambient") || has(L"easy listening")) return L"Lounge";
    if (has(L"piano")) return L"Piano";
    if (has(L"spoken") || has(L"podcast") || has(L"audiobook") || has(L"comedy")) return L"Spoken Word";
    if (has(L"pop")) return L"Pop";
    return L"Flat";
}

bool SelfCheck() {
    const auto lines = ParseTtml(
        L"<tt><body><div><p begin=\"1.5\" end=\"0:03.25\"><span begin=\"1.5\">Rock &amp;</span> <span>roll</span></p>"
        L"<p begin=\"00:01:00.000\" end=\"61s\">one<br/>more</p><p begin=\"x\" end=\"2\">bad</p></div></body></tt>");
    if (lines.size() != 2 || lines[0].start != 1500 || lines[0].end != 3250 || lines[0].text != L"Rock & roll" ||
        lines[1].start != 60000 || lines[1].end != 61000 || lines[1].text != L"one more")
        return false;
    return PresetForGenre(L"Hip-Hop/Rap") == L"Hip-Hop" && PresetForGenre(L"R&B/Soul") == L"R&B" &&
           PresetForGenre(L"Alternative") == L"Rock" && PresetForGenre(L"K-Pop") == L"Pop" &&
           PresetForGenre(L"Dance") == L"Dance" && PresetForGenre(L"Bossa Nova") == L"Flat";
}

void Attach() {
    try {
        if (!g.dispatcher) g.dispatcher = mud::DispatcherQueue::GetForCurrentThread();
        if (ot::core::IniValue(L"floating-lyrics", L"0") == L"1") SetFloatingLyrics(true);
        if (ot::core::IniValue(L"genre-eq", L"0") == L"1") SetGenreEq(true);
    } catch (...) {
    }
}

void Detach() {
    try {
        if (g.timer) g.timer.Stop();
        CloseWindow();
        g.lyrics = false;
        if (g.genreEq) RestoreUserEq();
        g.genreEq = false;
    } catch (...) {
    }
}

bool FloatingLyrics() { return g.lyrics; }

void SetLyricsLook(const mux::Media::Brush& background, const mux::Media::Brush& text) {
    try {
        g.lookBackground = background;
        g.lookText = text;
        StyleWindow();
    } catch (...) {
    }
}

void SetFloatingLyrics(bool on) {
    try {
        if (!g.dispatcher) g.dispatcher = mud::DispatcherQueue::GetForCurrentThread();
        g.lyrics = on;
        ot::core::SetIniValue(L"floating-lyrics", on ? L"1" : L"0");
        if (on) OpenWindow();
        else CloseWindow();
        g.song = 0;
        UpdateTimer();
        Write(L"floating lyrics %s", on ? L"on" : L"off");
    } catch (winrt::hresult_error const& e) {
        g.lyrics = false;
        Fail(L"floating lyrics", e);
    } catch (...) {
        g.lyrics = false;
    }
}

bool GenreEq() { return g.genreEq; }

void SetGenreEq(bool on) {
    try {
        if (!g.dispatcher) g.dispatcher = mud::DispatcherQueue::GetForCurrentThread();
        if (on == g.genreEq) return;
        g.genreEq = on;
        ot::core::SetIniValue(L"genre-eq", on ? L"1" : L"0");
        if (on) {
            SaveUserEq();
            g.genre.clear();
            TickGenre();
        } else {
            RestoreUserEq();
        }
        UpdateTimer();
        Write(L"genre EQ %s", on ? L"on" : L"off");
    } catch (winrt::hresult_error const& e) {
        Fail(L"genre EQ", e);
    } catch (...) {
    }
}

}  // namespace ot::extras
