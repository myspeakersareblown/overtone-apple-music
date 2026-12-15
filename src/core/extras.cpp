// Floating lyrics and genre-matched equalizer, on Apple Music's own player API (AMP.Services):
//   - lyrics: NowPlayingItem.LyricsInfo -> LyricsSongInfo.LinesAtTime(CurrentPosition) gives the line being sung;
//     the window is a WinUI window of our own on Apple Music's UI thread, always on top, draggable anywhere.
//   - genre EQ: on each new song, Apple's equalizer switches to the built-in preset named after its genre.
#include "pch.h"

#include <winrt/Microsoft.UI.Xaml.Documents.h>

#include "core.h"
#include "discord.h"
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

struct Word {
    int64_t start = 0, end = 0;  // milliseconds
    std::wstring text;           // with the space that follows it, if any
};

struct Line {
    int64_t start = 0, end = 0;  // milliseconds
    std::wstring text;
    std::vector<Word> words;     // word timing, when the lyrics have it
};

struct State {
    mud::DispatcherQueue dispatcher{nullptr};
    mud::DispatcherQueueTimer timer{nullptr};  // while either feature is on: 4 ticks a second, 20 while lyrics show

    bool lyrics = false;
    mux::Window window{nullptr};
    muxc::TextBlock line1{nullptr}, line2{nullptr};
    muxc::Border quality{nullptr};         // the audio-quality badge in the window's corner
    muxc::TextBlock qualityText{nullptr};
    int shownFormat = -1;                  // the AudioFormat last shown on the badge (-1 = none yet)
    uint64_t song = 0;
    std::vector<Line> lines;  // this song's timed lines, from its TTML
    bool loaded = false;
    bool requested = false;  // asked Apple to load this song's lyrics
    bool visible = false;    // the window hides while there are no synced lyrics
    int shownLine = -2;          // index of the line on screen: -1 the note before the first line, -2 nothing yet
    int lit = -1;                // how many of its words are lit
    std::vector<mux::Documents::Run> runs;  // its words
    std::wstring shown2;         // the next line on screen
    mux::Media::Brush bright{nullptr}, dim{nullptr};  // sung and not yet sung words
    // The glow: light from the letters themselves, a blurred shadow cut from the current line's own text in its
    // colour. Unsung words are dim, so the light is on the sung ones.
    mux::FrameworkElement lineHost{nullptr};  // the current line with its glow, moved as one
    winrt::Microsoft::UI::Composition::DropShadow glow{nullptr};
    winrt::Microsoft::UI::Composition::SpriteVisual glowSprite{nullptr};
    int64_t rawPosition = -1, rawAt = 0, smoothed = 0;  // SmoothPosition
    mux::Media::Brush lookBackground{nullptr}, lookText{nullptr};  // the active theme's (SetLyricsLook)

    bool discord = false;         // Discord status (off unless switched on in Settings)
    bool genreEq = false;
    std::wstring genre;           // the genre the equalizer was last set for
    std::wstring preset;          // the preset last switched to
    bool saved = false;           // the user's own equalizer setting, put back when the EQ turns off
    uint64_t originalPreset = 0;
    bool originalEnabled = false;
    std::wstring customEq;         // the active Overtone EQ preset tag ("" = off); exclusive with genreEq
    uint64_t customPreset = 0;     // persistent id of our "Overtone EQ" preset (0 = not created yet)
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

void ForgetGlow() {
    g.lineHost = nullptr;
    g.glow = nullptr;
    g.glowSprite = nullptr;
}

// Forgets what is on screen, so the next tick writes everything again.
void ResetShown() {
    g.shownLine = -2;
    g.lit = -1;
    g.runs.clear();
    g.shown2.clear();
    g.shownFormat = -1;  // re-apply the quality badge on the next tick
}

// Fades an element in and lifts it a little, on the compositor (Apple's lyrics move the same way).
void Glide(const mux::UIElement& element, float rise) {
    try {
        auto visual = mux::Hosting::ElementCompositionPreview::GetElementVisual(element);
        auto compositor = visual.Compositor();
        mux::Hosting::ElementCompositionPreview::SetIsTranslationEnabled(element, true);
        auto ease = compositor.CreateCubicBezierEasingFunction({0.1f, 0.9f}, {0.2f, 1.0f});
        auto fade = compositor.CreateScalarKeyFrameAnimation();
        fade.InsertKeyFrame(0.0f, 0.0f);
        fade.InsertKeyFrame(1.0f, 1.0f, ease);
        fade.Duration(std::chrono::milliseconds(280));
        auto slide = compositor.CreateVector3KeyFrameAnimation();
        slide.InsertKeyFrame(0.0f, {0.0f, rise, 0.0f});
        slide.InsertKeyFrame(1.0f, {0.0f, 0.0f, 0.0f}, ease);
        slide.Duration(std::chrono::milliseconds(360));
        visual.StartAnimation(L"Opacity", fade);
        visual.StartAnimation(L"Translation", slide);
    } catch (...) {
    }
}

// Puts line `index` on screen (its words lit up to `ms`) with `next` under it.
void ShowLine(int index, int64_t ms, const std::wstring& next) {
    if (!g.line1) return;
    if (index != g.shownLine) {
        g.shownLine = index;
        g.lit = -1;
        g.runs.clear();
        auto inlines = g.line1.Inlines();
        inlines.Clear();
        auto add = [&](const std::wstring& text) {
            mux::Documents::Run run;
            run.Text(text);
            inlines.Append(run);
            g.runs.push_back(run);
        };
        if (index < 0) add(L"\u266A");
        else if (g.lines[index].words.empty()) add(g.lines[index].text);
        else
            for (auto const& word : g.lines[index].words) add(word.text);
        Glide(g.lineHost ? g.lineHost : g.line1, 12.0f);
    }
    // words light up as they are sung; a line without word timing is lit whole
    int lit = static_cast<int>(g.runs.size());
    if (index >= 0 && !g.lines[index].words.empty()) {
        lit = 0;
        for (auto const& word : g.lines[index].words) {
            if (word.start > ms) break;
            ++lit;
        }
    }
    if (lit != g.lit) {
        g.lit = lit;
        for (size_t i = 0; i < g.runs.size(); ++i) g.runs[i].Foreground(static_cast<int>(i) < lit ? g.bright : g.dim);
    }
    if (next != g.shown2) {
        g.shown2 = next;
        g.line2.Text(next);
        Glide(g.line2, 8.0f);
    }
}

void StyleWindow() {
    if (!g.window || !g.line1) return;
    if (auto root = g.window.Content().try_as<muxc::Panel>())
        root.Background(g.lookBackground ? g.lookBackground : mux::Media::SolidColorBrush(winrt::Windows::UI::Color{0, 0, 0, 0}));
    auto text = g.lookText ? g.lookText : mux::Media::SolidColorBrush(winrt::Windows::UI::Color{255, 255, 255, 255});
    g.line1.Foreground(text);
    g.line2.Foreground(text);
    winrt::Windows::UI::Color c{255, 255, 255, 255};
    if (auto solid = text.try_as<mux::Media::SolidColorBrush>()) c = solid.Color();
    g.bright = mux::Media::SolidColorBrush(c);
    if (g.glow) g.glow.Color(c);
    c.A = static_cast<uint8_t>(c.A * 0.38);
    g.dim = mux::Media::SolidColorBrush(c);
    g.lit = -1;  // recolour the words on the next tick
    g.shownFormat = -1;  // recolour the quality badge too
}

// Shows the current song's audio quality (Lossless, Hi-Res, Atmos...) in the window's corner, themed like the
// lyrics; hidden for ordinary AAC. Only reads Apple's NowPlayingItem; nothing is changed.
void UpdateQuality(const ampm::NowPlayingItem& now) {
    if (!g.quality || !g.qualityText) return;
    const int fmt = now ? static_cast<int>(now.AudioFormat()) : 0;
    if (fmt == g.shownFormat) return;
    g.shownFormat = fmt;
    const wchar_t* label =
        fmt == 1 ? L"LOSSLESS" : fmt == 2 ? L"HI-RES LOSSLESS" : fmt == 3 ? L"DOLBY ATMOS" :
        fmt == 4 ? L"SPATIAL" : fmt == 5 ? L"SURROUND" : nullptr;  // 0 = Other (ordinary AAC)
    if (!label) return g.quality.Visibility(mux::Visibility::Collapsed);
    g.qualityText.Text(label);
    g.quality.Visibility(mux::Visibility::Visible);
    std::wstring tip(now.AudioFormatBitDepth());  // e.g. "24-bit"
    if (const std::wstring rate(now.AudioFormatSampleRate()); !rate.empty())
        tip += (tip.empty() ? L"" : L" / ") + rate;  // e.g. "24-bit / 192 kHz"
    muxc::ToolTipService::SetToolTip(g.quality, tip.empty() ? nullptr : winrt::box_value(winrt::hstring(tip)));
    auto text = g.lookText ? g.lookText : mux::Media::SolidColorBrush(winrt::Windows::UI::Color{255, 255, 255, 255});
    g.qualityText.Foreground(text);
    winrt::Windows::UI::Color c{255, 255, 255, 255};
    if (auto solid = text.try_as<mux::Media::SolidColorBrush>()) c = solid.Color();
    c.A = static_cast<uint8_t>(c.A * 0.14);  // a faint chip behind the text, in the theme's colour
    g.quality.Background(mux::Media::SolidColorBrush(c));
}

void CloseWindow() {
    if (!g.window) return;
    auto window = g.window;
    g.window = nullptr;
    g.visible = false;
    if (g.timer) g.timer.Interval(std::chrono::milliseconds(250));
    g.line1 = g.line2 = nullptr;
    g.quality = nullptr;
    g.qualityText = nullptr;
    ForgetGlow();
    ResetShown();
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
                    L"<Grid x:Name=\"OvertoneLineHost\"><Grid x:Name=\"OvertoneGlow\" IsHitTestVisible=\"False\"/>"
                    L"<TextBlock x:Name=\"OvertoneLyric\" FontSize=\"26\" FontWeight=\"SemiBold\" TextAlignment=\"Center\" "
                    L"TextTrimming=\"CharacterEllipsis\" Foreground=\"#FFFFFFFF\"/></Grid>"
                    L"<TextBlock x:Name=\"OvertoneLyricNext\" FontSize=\"16\" Opacity=\"0.55\" TextAlignment=\"Center\" "
                    L"TextTrimming=\"CharacterEllipsis\" Foreground=\"#FFFFFFFF\"/>"
                    L"</StackPanel>"
                    L"<Border x:Name=\"OvertoneQuality\" HorizontalAlignment=\"Right\" VerticalAlignment=\"Top\" "
                    L"CornerRadius=\"4\" Padding=\"7,2\" Visibility=\"Collapsed\">"
                    L"<TextBlock x:Name=\"OvertoneQualityText\" FontSize=\"11\" FontWeight=\"SemiBold\"/></Border>"
                    L"</Grid>")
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
        g.quality = nullptr;
        g.qualityText = nullptr;
        ResetShown();  // a reopened window starts blank, so the next tick must write both lines
    });
    g.line1 = root.FindName(L"OvertoneLyric").as<muxc::TextBlock>();
    g.line2 = root.FindName(L"OvertoneLyricNext").as<muxc::TextBlock>();
    g.quality = root.FindName(L"OvertoneQuality").as<muxc::Border>();
    g.qualityText = root.FindName(L"OvertoneQualityText").as<muxc::TextBlock>();
    // the glow (see State)
    try {
        ForgetGlow();  // a reopened window builds its own
        g.lineHost = root.FindName(L"OvertoneLineHost").as<mux::FrameworkElement>();
        auto host = root.FindName(L"OvertoneGlow").as<mux::UIElement>();
        auto compositor = mux::Hosting::ElementCompositionPreview::GetElementVisual(host).Compositor();
        auto shadow = compositor.CreateDropShadow();
        shadow.BlurRadius(9.0f);
        shadow.Opacity(0.75f);
        shadow.Mask(g.line1.GetAlphaMask());
        auto sprite = compositor.CreateSpriteVisual();
        sprite.Shadow(shadow);
        mux::Hosting::ElementCompositionPreview::SetElementChildVisual(host, sprite);
        g.glow = shadow;
        g.glowSprite = sprite;
        // the light covers the line's whole cell; the glow layer stretches across it (the line's own size read 0 wide)
        host.as<mux::FrameworkElement>().SizeChanged([](auto&&, mux::SizeChangedEventArgs const& e) {
            if (!g.glowSprite) return;
            const float w = e.NewSize().Width, h = e.NewSize().Height;
            Write(L"floating lyrics: glow %.0fx%.0f", w, h);
            g.glowSprite.Size({w, h});
        });
    } catch (winrt::hresult_error const& e) {
        Fail(L"floating lyrics glow", e);
        ForgetGlow();
    } catch (...) {
        Write(L"floating lyrics glow failed");
        ForgetGlow();
    }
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

// Word timing: the innermost <span begin=".." end="..">word</span> elements, each keeping the space after it.
std::vector<Word> ParseWords(const std::wstring& xml) {
    std::vector<Word> words;
    for (size_t at = xml.find(L"<span"); at != std::wstring::npos; at = xml.find(L"<span", at + 1)) {
        const size_t tagEnd = xml.find(L'>', at);
        const size_t close = tagEnd == std::wstring::npos ? std::wstring::npos : xml.find(L"</span>", tagEnd);
        if (close == std::wstring::npos) break;
        const std::wstring inner = xml.substr(tagEnd + 1, close - tagEnd - 1);
        if (inner.find(L'<') != std::wstring::npos) continue;  // a span of spans (background vocals): its words follow
        const std::wstring tag = xml.substr(at, tagEnd - at);
        Word word{ParseClock(Attribute(tag, L"begin")), ParseClock(Attribute(tag, L"end")), PlainText(inner)};
        const size_t after = close + 7;
        if ((after < xml.size() && iswspace(xml[after])) || (!inner.empty() && iswspace(inner.back()))) word.text += L' ';
        if (word.start >= 0 && !word.text.empty()) words.push_back(std::move(word));
    }
    return words;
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
        line.words = ParseWords(ttml.substr(tagEnd + 1, close - tagEnd - 1));
        if (line.start >= 0 && line.end > line.start && !line.text.empty()) lines.push_back(std::move(line));
    }
    return lines;
}

// Shows the window only while there are synced lyrics, without taking focus from Apple Music.
void ShowWindow(bool show) {
    if (!g.window || show == g.visible) return;
    g.visible = show;
    auto app = g.window.AppWindow();
    if (g.timer) g.timer.Interval(std::chrono::milliseconds(show ? 50 : 250));  // word timing needs the quick tick
    if (show) app.Show(false);
    else app.Hide();
}

// Apple updates the play position only a few times a second. Between updates, count on from the last one at
// the playing speed, so words light on time instead of in bursts; never step back for a late update, only for
// a real seek. kLeadMs lights each word a moment early, the way it is felt.
constexpr int64_t kLeadMs = 120;

template <typename Now>
int64_t SmoothPosition(const amp::Player& player, const Now& now) {
    using namespace std::chrono;
    const int64_t raw = duration_cast<milliseconds>(now.CurrentPosition()).count();
    const int64_t clock = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    if (raw != g.rawPosition) {
        g.rawPosition = raw;
        g.rawAt = clock;
    }
    double rate = 1.0;
    bool playing = false;
    if (auto state = player.PlayerState()) {
        playing = state.IsPlaying();
        if (state.TargetPlayRate() > 0) rate = state.TargetPlayRate();
    }
    int64_t estimate = raw + (playing ? static_cast<int64_t>(std::min<int64_t>(clock - g.rawAt, 1500) * rate) : 0);
    if (estimate < g.smoothed && g.smoothed - estimate < 1500) estimate = g.smoothed;
    g.smoothed = estimate;
    return estimate + kLeadMs;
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
        g.rawPosition = -1;
        g.smoothed = 0;
        ResetShown();
        g.requested = false;
    }
    UpdateQuality(now);  // self-gates: only does work when the format changes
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
    const int64_t ms = SmoothPosition(player, now);
    // the line that started last stays up through the gap before the next one, like Apple's own lyrics pane
    int index = -1;
    for (size_t i = 0; i < g.lines.size() && g.lines[i].start <= ms; ++i) index = static_cast<int>(i);
    ShowLine(index, ms, index + 1 < static_cast<int>(g.lines.size()) ? g.lines[index + 1].text : std::wstring());
    ShowWindow(true);
}

// ---------------------------------------------------------------- genre equalizer

// Finds Apple's built-in preset by name and makes it the active, enabled equalizer setting.
void UsePreset(const std::wstring& name) {
    auto player = amp::Player::Current();
    if (!player) return;
    player.GetEQPresetsAsync().Completed([name](auto const& op, wf::AsyncStatus status) {
        if (status != wf::AsyncStatus::Completed || !g.dispatcher) return;
        try {  // a background thread: an exception here would end Apple Music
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
        } catch (...) {
        }
    });
}

void TickGenre() {
    auto player = amp::Player::Current();
    auto now = player ? player.NowPlayingItem() : nullptr;
    if (!now) return;
    const std::wstring genre(now.Genre());
    if (genre == g.genre) return;
    // Switching the equalizer while a song is starting makes Apple's player skip ahead, so a quick skip became
    // several. Wait until the song has really started; skipped-through songs never change the equalizer.
    if (now.CurrentPosition() < std::chrono::seconds(2)) return;
    g.genre = genre;
    std::wstring preset = ot::extras::PresetForGenre(genre);
    if (preset == g.preset) return;  // same preset: nothing to switch
    g.preset = preset;
    UsePreset(preset);
}

void SaveUserEq() {
    if (g.saved) return;
    auto player = amp::Player::Current();
    if (!player) return;
    g.saved = true;
    player.GetCurrentEQPresetAsync().Completed([](auto const& op, wf::AsyncStatus status) {
        try {  // runs on a background thread: an exception here would end Apple Music
            if (status == wf::AsyncStatus::Completed) g.originalPreset = op.GetResults();
        } catch (...) {
        }
    });
    player.GetEQEnabledAsync().Completed([](auto const& op, wf::AsyncStatus status) {
        try {
            if (status == wf::AsyncStatus::Completed) g.originalEnabled = op.GetResults();
        } catch (...) {
        }
    });
}

void RestoreUserEq() {
    if (!g.saved) return;
    g.saved = false;
    g.genre.clear();
    g.preset.clear();
    auto player = amp::Player::Current();
    if (!player || !g.originalPreset) return;
    player.SetCurrentEQPresetAsync(g.originalPreset);
    player.SetCurrentEQPresetEnabledAsync(g.originalPreset, g.originalEnabled);
    Write(L"EQ: your own equalizer setting is back");
}

// Overtone's own EQ presets, built by combining Apple's built-in presets, so the band count and the level
// scale are always Apple's own (no guessing). `cap` is the largest level Apple itself uses, the safe envelope.
std::vector<int32_t> CustomLevels(const std::wstring& which, const std::vector<int32_t>& bass,
                                  const std::vector<int32_t>& treble, const std::vector<int32_t>& vocal, int32_t cap) {
    const size_t n = bass.size();
    auto at = [](const std::vector<int32_t>& v, size_t i) { return i < v.size() ? v[i] : 0; };
    std::vector<int32_t> out(n, 0);
    for (size_t i = 0; i < n; ++i) {
        double v = which == L"superbass" ? bass[i] * 1.6
                 : which == L"vshape"    ? at(bass, i) + at(treble, i)
                 : which == L"warm"      ? at(bass, i) - at(treble, i)
                 : which == L"vocal"     ? at(vocal, i) * 1.4
                                         : 0.0;
        out[i] = static_cast<int32_t>(std::clamp(v, double(-cap), double(cap)));
    }
    return out;
}

// Applies an Overtone EQ preset: reads Apple's presets, builds ours from them, and makes it the current EQ.
void ApplyCustom(const std::wstring& which) {
    auto player = amp::Player::Current();
    if (!player) return;
    player.GetEQPresetsAsync().Completed([which](auto const& op, wf::AsyncStatus status) {
        if (status != wf::AsyncStatus::Completed || !g.dispatcher) return;
        try {  // a background thread: an exception here would end Apple Music
        g.dispatcher.TryEnqueue([op, which] {
            try {
                auto player = amp::Player::Current();
                if (!player || g.customEq != which) return;  // changed while we were loading
                std::vector<int32_t> bass, treble, vocal;
                amp::EQPreset ours{nullptr};
                int32_t cap = 0;
                for (auto const& p : op.GetResults()) {
                    std::vector<int32_t> lv;
                    if (auto levels = p.Levels())
                        for (int32_t x : levels) { lv.push_back(x); cap = (std::max)(cap, static_cast<int32_t>(std::abs(x))); }
                    const std::wstring name = Lower(std::wstring(p.Name()));
                    if (name == L"bass booster") bass = lv;
                    else if (name == L"treble booster") treble = lv;
                    else if (name == L"vocal booster") vocal = lv;
                    if (_wcsicmp(p.Name().c_str(), L"Overtone EQ") == 0) ours = p;
                }
                if (bass.empty()) { Write(L"custom EQ: no built-in presets to build from"); return; }
                if (cap <= 0) cap = 12;
                auto target = CustomLevels(which, bass, treble, vocal, cap);
                if (ours) {  // reuse our one preset: just change its levels
                    ours.Levels(winrt::single_threaded_vector(std::move(target)));
                    player.SetEQPresetValuesAsync(ours);
                    g.customPreset = ours.PersistentID();
                    player.SetCurrentEQPresetAsync(g.customPreset);
                    player.SetCurrentEQPresetEnabledAsync(g.customPreset, true);
                    Write(L"custom EQ: %s", which.c_str());
                } else {  // first use: create it, then make it current
                    amp::EQPreset preset(L"Overtone EQ");
                    preset.Levels(winrt::single_threaded_vector(std::move(target)));
                    player.CreateEQPresetAsync(preset).Completed([which](auto const& cop, wf::AsyncStatus st) {
                        if (st != wf::AsyncStatus::Completed || !g.dispatcher) return;
                        try {
                            const uint64_t id = cop.GetResults();
                            g.dispatcher.TryEnqueue([id, which] {
                                try {
                                    auto pl = amp::Player::Current();
                                    if (!pl || g.customEq != which) return;
                                    g.customPreset = id;
                                    pl.SetCurrentEQPresetAsync(id);
                                    pl.SetCurrentEQPresetEnabledAsync(id, true);
                                    Write(L"custom EQ: %s (created the preset)", which.c_str());
                                } catch (...) {
                                }
                            });
                        } catch (...) {
                        }
                    });
                }
            } catch (winrt::hresult_error const& e) {
                Fail(L"custom EQ", e);
            } catch (...) {
            }
        });
        } catch (...) {
        }
    });
}

// ---------------------------------------------------------------- the shared timer

// Sends the playing song to Discord; paused or stopped clears it. discord.cpp skips anything unchanged.
void TickDiscord() {
    auto player = amp::Player::Current();
    auto now = player ? player.NowPlayingItem() : nullptr;
    auto state = player ? player.PlayerState() : nullptr;
    if (!now || !state || !state.IsPlaying()) return ot::discord::Clear();
    using std::chrono::duration_cast;
    using std::chrono::milliseconds;
    // Artist and Album are often empty; the subtitle (what the player bar shows) reads "Artist — Album"
    std::wstring artist(now.Artist()), album(now.Album());
    const std::wstring subtitle(now.Subtitle());
    const size_t dash = subtitle.find(L" — ");
    if (artist.empty()) artist = subtitle.substr(0, dash);
    if (album.empty() && dash != std::wstring::npos) album = subtitle.substr(dash + 3);
    std::wstring catalogId;  // Apple's id for this exact release, so Discord gets the cover Apple Music shows
    try {
        if (auto driven = now.try_as<ampm::IContentDescriptorDriven>())
            if (auto descriptor = driven.ContentDescriptor()) catalogId = descriptor.AdamId();
    } catch (...) {
    }
    ot::discord::Show(std::wstring(now.Name()), artist, album, catalogId, duration_cast<milliseconds>(now.CurrentPosition()).count(),
                      duration_cast<milliseconds>(now.Duration()).count());
}

void UpdateTimer() {
    const bool want = g.lyrics || g.genreEq || g.discord;
    if (want && !g.timer && g.dispatcher) {
        g.timer = g.dispatcher.CreateTimer();
        g.timer.Interval(std::chrono::milliseconds(250));  // quick (50 ms) only while lyrics are on screen: ShowWindow
        g.timer.Tick([](auto&&, auto&&) {
            try {
                if (g.lyrics) TickLyrics();
                if (g.genreEq) TickGenre();  // one string compare: cheap at any tick rate
                if (g.discord) TickDiscord();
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
        lines[1].start != 60000 || lines[1].end != 61000 || lines[1].text != L"one more" || lines[0].words.size() != 1 ||
        lines[0].words[0].start != 1500 || lines[0].words[0].text != L"Rock & " || !lines[1].words.empty())
        return false;
    return PresetForGenre(L"Hip-Hop/Rap") == L"Hip-Hop" && PresetForGenre(L"R&B/Soul") == L"R&B" &&
           PresetForGenre(L"Alternative") == L"Rock" && PresetForGenre(L"K-Pop") == L"Pop" &&
           PresetForGenre(L"Dance") == L"Dance" && PresetForGenre(L"Bossa Nova") == L"Flat";
}

void Attach(winrt::Microsoft::UI::WindowId mainWindow) {
    try {
        if (!g.dispatcher) g.dispatcher = mud::DispatcherQueue::GetForCurrentThread();
        static bool watching = false;  // once per Apple Music: the window outlives detach and re-attach
        if (!watching) {
            if (auto app = mainWindow.Value ? muw::AppWindow::GetFromWindowId(mainWindow) : nullptr) {
                app.Destroying([](auto&&, auto&&) {
                    try {
                        CloseWindow();
                    } catch (...) {
                    }
                });
                watching = true;
            }
        }
        if (ot::core::IniValue(L"floating-lyrics", L"0") == L"1") SetFloatingLyrics(true);
        if (ot::core::IniValue(L"genre-eq", L"0") == L"1") SetGenreEq(true);
        if (const std::wstring eq = ot::core::IniValue(L"custom-eq", L""); !eq.empty()) SetCustomEq(eq);
        if (ot::core::IniValue(L"discord-status", L"0") == L"1") SetDiscord(true);
    } catch (...) {
    }
}

void Detach() {
    try {
        if (g.timer) g.timer.Stop();
        CloseWindow();
        g.lyrics = false;
        if (g.genreEq || !g.customEq.empty()) RestoreUserEq();  // put the user's own EQ back, custom or genre
        if (g.discord) ot::discord::Clear();
        g.discord = false;
        g.genreEq = false;
        g.customEq.clear();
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

bool Discord() { return g.discord; }

void SetDiscord(bool on) {
    try {
        if (!g.dispatcher) g.dispatcher = mud::DispatcherQueue::GetForCurrentThread();
        g.discord = on;
        ot::core::SetIniValue(L"discord-status", on ? L"1" : L"0");
        if (!on) ot::discord::Clear();
        UpdateTimer();
        Write(L"discord status %s", on ? L"on" : L"off");
    } catch (...) {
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
            if (!g.customEq.empty()) { g.customEq.clear(); ot::core::SetIniValue(L"custom-eq", L""); }  // exclusive
            SaveUserEq();
            g.genre.clear();
            TickGenre();
        } else if (g.customEq.empty()) {
            RestoreUserEq();
        }
        UpdateTimer();
        Write(L"genre EQ %s", on ? L"on" : L"off");
    } catch (winrt::hresult_error const& e) {
        Fail(L"genre EQ", e);
    } catch (...) {
    }
}

std::wstring CustomEq() { return g.customEq; }

void SetCustomEq(const std::wstring& which) {
    try {
        if (!g.dispatcher) g.dispatcher = mud::DispatcherQueue::GetForCurrentThread();
        if (which == g.customEq) return;
        g.customEq = which;
        ot::core::SetIniValue(L"custom-eq", which);
        if (!which.empty()) {
            if (g.genreEq) {  // exclusive with genre EQ: take over without putting the user's EQ back yet
                g.genreEq = false;
                ot::core::SetIniValue(L"genre-eq", L"0");
                g.genre.clear();
                g.preset.clear();
                UpdateTimer();
            }
            SaveUserEq();
            ApplyCustom(which);
        } else if (!g.genreEq) {
            RestoreUserEq();
        }
        Write(L"custom EQ %s", which.empty() ? L"off" : which.c_str());
    } catch (winrt::hresult_error const& e) {
        Fail(L"custom EQ", e);
    } catch (...) {
    }
}

}  // namespace ot::extras
