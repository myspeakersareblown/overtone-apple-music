// Overtone playback features on Apple Music's own player (AMP.Services.Player / PlayQueue, a private WinRT
// API projected from the installed app's metadata): sleep timer and playback speed, and the hand-off to extras.
// Every call is guarded: if Apple changes these interfaces the feature logs it and switches itself off.
#include "pch.h"

#include "core.h"
#include "discord.h"
#include "extras.h"
#include "log.h"
#include "player.h"
#include "song.h"
#include "viz.h"
#include "vizlook.h"
#include "vizview.h"

namespace amp = winrt::AMP::Services;
namespace ampm = winrt::AMP::Services::CommonModels;
namespace wf = winrt::Windows::Foundation;
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace muxm = winrt::Microsoft::UI::Xaml::Media;
namespace mud = winrt::Microsoft::UI::Dispatching;
using Color = winrt::Windows::UI::Color;
using ot::log::Write;

namespace {

constexpr size_t kLookahead = 12;  // only arrange the next dozen songs

// Four-point sparkle with a small companion star, 20x20 grid.
constexpr wchar_t kSparkle[] =
    L"M9,2 C9.5,6.3 11.7,8.5 16,9 C11.7,9.5 9.5,11.7 9,16 C8.5,11.7 6.3,9.5 2,9 C6.3,8.5 8.5,6.3 9,2 Z "
    L"M15.5,12.5 C15.7,14.1 16.4,14.8 18,15 C16.4,15.2 15.7,15.9 15.5,17.5 C15.3,15.9 14.6,15.2 13,15 "
    L"C14.6,14.8 15.3,14.1 15.5,12.5 Z";

struct Queue {
    uint64_t current = 0;
    std::vector<uint64_t> next;      // what plays after the current song: "Playing Next" first, then the rest
    std::vector<uint64_t> autoplay;  // Apple's own Autoplay recommendations (the Next Autoplay section)
};

struct State {
    DWORD thread = 0;  // the UI thread of Apple Music's main window, from Attach until Detach
    mud::DispatcherQueue dispatcher{nullptr};
    // Smart Shuffle: a sparkle button that mixes Apple's own Autoplay picks into the queue every few songs.
    muxc::Panel host{nullptr};
    muxc::Button button{nullptr};
    muxc::PathIcon icon{nullptr};
    mux::Shapes::Ellipse dot{nullptr};
    Color accent{255, 250, 45, 72};
    bool smart = false, busy = false, shuffleWasOn = true, autoplayWasOn = false;
    int every = 3;            // mix a song in after every `every` songs (Settings)
    std::set<uint64_t> ours;  // queue items Smart Shuffle moved up (marked with the dot)
    amp::PlayQueue queue{nullptr};    // the queue subscribed to, from Attach until Detach
    winrt::event_token queueToken{};  // its EnginePlayQueueChanged
    ampm::PlayQueueViewModel queueModel{nullptr};  // our own Up Next model; keeps the queue filled with the panel closed
    winrt::event_token queueModelToken{};
    mud::DispatcherQueueTimer sleepTimer{nullptr};
    int sleepMinutes = 0;
    mud::DispatcherQueueTimer fadeTimer{nullptr};  // the sleep timer's last 30 seconds: volume down, then pause
    int fadeStep = 0;
    double fadeFrom = -1;  // the volume before the fade, -1 = not fading
    double originalRate = 0;  // 0 = never changed
};
// Never destroyed: it holds Apple Music objects, which must not be released while the process exits.
State& g = *new State();  // touched only on the owning UI thread

bool WrongThread() { return g.thread && g.thread != GetCurrentThreadId(); }

void Fail(const wchar_t* what, winrt::hresult_error const& e) {
    Write(L"%s failed: 0x%08X %s", what, static_cast<unsigned>(e.code()), e.message().c_str());
}

Queue ReadQueue() {
    Queue q;
    auto pq = amp::PlayQueue::Current();
    if (!pq) return q;
    std::vector<uint64_t> manual, main;
    for (auto const& model : pq.Sections()) {
        auto section = model.try_as<amp::IPlayQueueSection>();
        auto container = model.try_as<ampm::IComponentModelContainer>();
        if (!section || !container || !container.Items()) continue;
        const auto kind = section.SectionKind();
        for (auto const& entry : container.Items()) {
            auto item = entry.try_as<ampm::IPlayQueueItem>();
            if (!item) continue;
            const uint64_t id = item.PlayQueueItemID();
            if (kind == amp::PlayQueueSectionKind::CurrentlyPlaying) q.current = id;
            else if (kind == amp::PlayQueueSectionKind::NextManuallyAdded) manual.push_back(id);
            else if (kind == amp::PlayQueueSectionKind::NextMain) main.push_back(id);
            else if (kind == amp::PlayQueueSectionKind::NextAutoPlay) q.autoplay.push_back(id);
        }
    }
    q.next = std::move(manual);
    q.next.insert(q.next.end(), main.begin(), main.end());
    if (q.next.empty() && g.queueModel) {  // the engine's sections can be empty; the Up Next model is not
        try {
            for (auto list : {g.queueModel.QueuedItemsOther(), g.queueModel.QueuedItems()})
                for (uint32_t i = 0; list && i < list.Size(); ++i)
                    if (const uint64_t id = g.queueModel.GetPlayQueueItemIDFromComponentModel(list.GetAt(i))) q.next.push_back(id);
            if (!q.current)
                if (auto player = amp::Player::Current())
                    if (auto now = player.NowPlayingItem()) q.current = now.PlayQueueItemID();
        } catch (...) {
        }
    }
    return q;
}

bool Contains(const std::vector<uint64_t>& v, uint64_t id) { return std::find(v.begin(), v.end(), id) != v.end(); }

// Which queue item the next mixed-in song goes after: every `every` songs (the current one counts), never next
// to one we already moved. 0 = nothing to do yet. Pure, so `overtone selftest` can check it.
uint64_t NextSlot(uint64_t current, const std::vector<uint64_t>& next, const std::set<uint64_t>& ours, int every) {
    int run = ours.count(current) ? 0 : 1;
    const size_t n = std::min(next.size(), kLookahead);
    for (size_t i = 0; i < n; ++i) {
        if (ours.count(next[i])) { run = 0; continue; }
        if (++run < every) continue;
        if (i + 1 < next.size() && ours.count(next[i + 1])) { run = 0; continue; }
        return next[i];
    }
    return 0;
}

bool NextSlotSelfCheck() {
    const std::set<uint64_t> none, placed{9};
    return NextSlot(1, {2, 3, 4, 5}, none, 3) == 3 &&           // 1, 2, 3, then a song
           NextSlot(1, {2, 3, 9, 4, 5, 6, 7}, placed, 3) == 6 &&  // the next gap after 4, 5, 6
           NextSlot(1, {2}, none, 3) == 0 &&                    // too few songs
           NextSlot(9, {2, 3, 4}, placed, 3) == 4 &&            // the current song was ours: count from 0
           NextSlot(1, {2, 3, 4, 5}, none, 2) == 2;             // every second song
}

void UpdateButton(uint64_t current) {
    if (!g.button) return;
    g.icon.Foreground(muxm::SolidColorBrush(g.smart ? g.accent : Color{0xB3, 255, 255, 255}));
    g.dot.Fill(muxm::SolidColorBrush(g.accent));
    const bool ours = g.smart && current && g.ours.count(current);
    g.dot.Visibility(ours ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    muxc::ToolTipService::SetToolTip(g.button, winrt::box_value(ours      ? L"Smart Shuffle: an Apple pick mixed in"
                                                              : g.smart ? L"Smart Shuffle is on"
                                                                        : L"Smart Shuffle"));
}

std::wstring ButtonXaml(double width, double height) {
    wchar_t size[64];
    swprintf_s(size, L"Width=\"%.0f\" Height=\"%.0f\"", width > 0 ? width : 40.0, height > 0 ? height : 40.0);
    return std::wstring(L"<Button xmlns=\"http://schemas.microsoft.com/winfx/2006/xaml/presentation\" "
                        L"xmlns:x=\"http://schemas.microsoft.com/winfx/2006/xaml\" x:Name=\"OvertoneSparkle\" ") + size +
           L" Padding=\"0\" CornerRadius=\"20\" BorderThickness=\"0\" Background=\"Transparent\" AutomationProperties.Name=\"Smart Shuffle\">"
           L"<Button.Resources><ResourceDictionary>"
           L"<SolidColorBrush x:Key=\"ButtonBackgroundPointerOver\" Color=\"#17FFFFFF\"/>"
           L"<SolidColorBrush x:Key=\"ButtonBackgroundPressed\" Color=\"#0DFFFFFF\"/>"
           L"<SolidColorBrush x:Key=\"ButtonBorderBrushPointerOver\" Color=\"Transparent\"/>"
           L"<SolidColorBrush x:Key=\"ButtonBorderBrushPressed\" Color=\"Transparent\"/>"
           L"</ResourceDictionary></Button.Resources>"
           L"<Grid Width=\"20\" Height=\"26\">"
           L"<Viewbox Width=\"17\" Height=\"17\" VerticalAlignment=\"Center\"><PathIcon x:Name=\"OvertoneSparkleIcon\" Data=\"" +
           kSparkle + L"\"/></Viewbox>"
           L"<Ellipse x:Name=\"OvertoneSparkleDot\" Width=\"4\" Height=\"4\" VerticalAlignment=\"Bottom\" HorizontalAlignment=\"Center\" Visibility=\"Collapsed\"/>"
           L"</Grid></Button>";
}

// Mixes Apple's own Autoplay picks into the queue: after every `every` songs, moves the next Autoplay song up
// into the Up Next list. Moving keeps the item's id, so a moved song is recognised next time (unlike a fresh
// insert). Nothing is fetched from the library.
void Arrange() {
    if (!g.smart || g.busy) return;
    try {
        auto player = amp::Player::Current();
        auto pq = amp::PlayQueue::Current();
        if (!player || !pq) return;
        // Only mix while music is actually playing: with the queue idle Apple renumbers it on every change.
        if (auto state = player.PlayerState(); !state || !state.IsPlaying()) return;
        const Queue q = ReadQueue();
        if (!q.current) return;
        for (auto it = g.ours.begin(); it != g.ours.end();)  // forget songs that played or were removed
            it = (*it == q.current || Contains(q.next, *it)) ? std::next(it) : g.ours.erase(it);
        UpdateButton(q.current);
        if (q.autoplay.empty()) return;  // Apple has no recommendations to pull from yet
        const uint64_t after = NextSlot(q.current, q.next, g.ours, g.every);
        if (!after) return;  // the next queue change brings us back
        const uint64_t song = q.autoplay.front();
        g.busy = true;
        g.ours.insert(song);
        Write(L"smart shuffle: moving Apple pick %llu in after %llu", song, after);
        pq.MovePlayQueueItemsAsync(winrt::single_threaded_vector<uint64_t>({song}), after).Completed(
            [](auto const&, wf::AsyncStatus status) {
                try {  // a background thread: an exception here would end Apple Music
                    g.dispatcher.TryEnqueue([status] {
                        g.busy = false;
                        if (status != wf::AsyncStatus::Completed) {
                            Write(L"smart shuffle: Apple did not move the song (status %d)", int(status));
                            return;
                        }
                        Arrange();
                    });
                } catch (...) {
                }
            });
    } catch (winrt::hresult_error const& e) {
        g.busy = false;
        Fail(L"smart shuffle", e);
    } catch (...) {
        g.busy = false;
    }
}

}  // namespace

namespace ot::player {

void Attach(const mux::FrameworkElement& anyElementInWindow, const std::wstring& accent) {
    try {
        if (WrongThread()) return;
        Color c{};
        if (ot::ui::ParseColor(accent, c)) g.accent = c;
        if (g.button) {  // already attached: just re-theme
            UpdateButton(0);
            return;
        }
        auto xamlRoot = anyElementInWindow.XamlRoot();
        auto shuffle = xamlRoot ? ot::ui::FindNamed(xamlRoot.Content(), L"ShuffleButton") : nullptr;
        auto host = shuffle ? muxm::VisualTreeHelper::GetParent(shuffle).try_as<muxc::Panel>() : nullptr;
        uint32_t index = 0;
        if (!host || !host.Children().IndexOf(shuffle, index)) return;  // transport bar not built yet
        auto button = mux::Markup::XamlReader::Load(ButtonXaml(shuffle.ActualWidth(), shuffle.ActualHeight())).as<muxc::Button>();
        g.icon = button.FindName(L"OvertoneSparkleIcon").as<muxc::PathIcon>();
        g.dot = button.FindName(L"OvertoneSparkleDot").as<mux::Shapes::Ellipse>();
        button.Click([](auto&&, auto&&) { SetSmartShuffle(!g.smart); });
        host.Children().InsertAt(index, button);
        g.thread = GetCurrentThreadId();
        g.dispatcher = mud::DispatcherQueue::GetForCurrentThread();
        g.host = host;
        g.button = button;
        // Apple's PlayQueue only fills its sections while something listens to it; subscribe for as long as
        // Overtone is attached so Smart Shuffle can read the queue (and the Autoplay picks) at any time.
        if (auto pq = amp::PlayQueue::Current(); pq && !g.queue) {
            g.queueToken = pq.EnginePlayQueueChanged([](auto&&, auto&&) {
                if (g.dispatcher) g.dispatcher.TryEnqueue([] { Arrange(); });
            });
            g.queue = pq;
        }
        if (!g.queueModel) {  // Apple keeps the queue filled only while an Up Next model exists; keep our own alive
            g.queueModel = ampm::PlayQueueViewModel();
            g.queueModelToken = g.queueModel.PlayQueueViewModelSectionsChanged([](auto&&, auto&&) {
                if (g.dispatcher) g.dispatcher.TryEnqueue([] { Arrange(); });
            });
        }
        g.every = std::clamp(_wtoi(ot::core::IniValue(L"smart-shuffle-every", L"3").c_str()), 2, 5);
        UpdateButton(0);
        Write(L"Smart Shuffle button added next to shuffle");
        ot::vizview::Attach(shuffle);
        auto environment = xamlRoot.ContentIslandEnvironment();  // null objects crash, they don't throw
        const auto window = environment ? environment.AppWindowId() : winrt::Microsoft::UI::WindowId{};
        ot::extras::Attach(window);
        ot::song::Attach(shuffle, window);
    } catch (winrt::hresult_error const& e) {
        Fail(L"adding the Smart Shuffle button", e);
    } catch (...) {
    }
}

void Detach() {
    if (WrongThread()) return;
    SetSmartShuffle(false);
    ot::vizview::Detach();
    ot::song::Detach();
    ot::extras::Detach();
    SetSleepTimer(0);
    try {
        if (g.queue) g.queue.EnginePlayQueueChanged(g.queueToken);
    } catch (...) {
    }
    g.queue = nullptr;
    g.queueToken = {};
    try {
        if (g.queueModel) g.queueModel.PlayQueueViewModelSectionsChanged(g.queueModelToken);
    } catch (...) {
    }
    g.queueModel = nullptr;
    g.queueModelToken = {};
    if (g.originalRate > 0) {
        try {
            if (auto player = amp::Player::Current()) player.SetTargetPlayRateAsync(g.originalRate);
        } catch (...) {
        }
        g.originalRate = 0;
    }
    try {
        uint32_t index = 0;
        if (g.host && g.button && g.host.Children().IndexOf(g.button, index)) {
            g.host.Children().RemoveAt(index);
            Write(L"Smart Shuffle button removed");
        }
    } catch (...) {
    }
    g.button = nullptr;
    g.icon = nullptr;
    g.dot = nullptr;
    g.host = nullptr;
    g.thread = 0;
}

bool SmartShuffle() { return g.smart; }

int SmartEvery() { return g.every; }

void SetSmartEvery(int songs) {
    g.every = std::clamp(songs, 2, 5);
    ot::core::SetIniValue(L"smart-shuffle-every", std::to_wstring(g.every));
}

void SetSmartShuffle(bool on) {
    if (WrongThread() || on == g.smart) return;
    try {
        auto pq = amp::PlayQueue::Current();
        auto player = amp::Player::Current();
        if (!pq || !player) {
            Write(L"smart shuffle: Apple Music's player is not available");
            return;
        }
        if (on) {
            if (!g.dispatcher) g.dispatcher = mud::DispatcherQueue::GetForCurrentThread();
            auto state = player.PlayerState();
            g.shuffleWasOn = state && state.ShuffleMode() != ampm::ShuffleMode::Off;
            if (!g.shuffleWasOn && state && state.CanShuffle()) player.SetShuffleModeAsync(ampm::ShuffleMode::Tracks);
            g.autoplayWasOn = pq.AutoPlayEnabled();
            if (!g.autoplayWasOn) pq.SetAutoPlayEnabledAsync(true);  // Autoplay feeds the picks we mix in
            g.smart = true;
            Write(L"smart shuffle on (shuffle was %s, autoplay was %s)", g.shuffleWasOn ? L"on" : L"off",
                  g.autoplayWasOn ? L"on" : L"off");
            Arrange();
        } else {
            g.smart = false;
            g.busy = false;
            std::vector<uint64_t> added;
            for (uint64_t id : ReadQueue().next)
                if (g.ours.count(id)) added.push_back(id);
            const size_t removed = added.size();
            if (!added.empty()) pq.DeletePlayQueueItemsAsync(winrt::single_threaded_vector(std::move(added)));
            if (!g.shuffleWasOn) player.SetShuffleModeAsync(ampm::ShuffleMode::Off);  // as the user had it
            if (!g.autoplayWasOn) pq.SetAutoPlayEnabledAsync(false);
            g.ours.clear();
            Write(L"smart shuffle off (removed %zu mixed-in song(s))", removed);
        }
        UpdateButton(0);
    } catch (winrt::hresult_error const& e) {
        g.smart = false;
        Fail(L"smart shuffle", e);
        UpdateButton(0);
    } catch (...) {
        g.smart = false;
    }
}

constexpr int kFadeSeconds = 30;

// Ends a sleep fade early (timer changed or Overtone turned off) and puts the volume back.
void StopFade() {
    if (g.fadeTimer) g.fadeTimer.Stop();
    if (g.fadeFrom < 0) return;
    try {
        if (auto player = amp::Player::Current()) player.SetVolumeAsync(g.fadeFrom);
    } catch (...) {
    }
    g.fadeFrom = -1;
}

// One second of the fade; the last one pauses and, once paused, puts the volume back for next time.
void FadeStep() {
    auto player = amp::Player::Current();
    if (!player || g.fadeFrom < 0) return StopFade();
    if (++g.fadeStep < kFadeSeconds) {
        player.SetVolumeAsync(g.fadeFrom * (kFadeSeconds - g.fadeStep) / kFadeSeconds);
        return;
    }
    g.fadeTimer.Stop();
    g.sleepMinutes = 0;
    const double volume = g.fadeFrom;
    g.fadeFrom = -1;
    player.PauseAsync().Completed([volume](auto&&, auto&&) {
        try {
            if (auto p = amp::Player::Current()) p.SetVolumeAsync(volume);
        } catch (...) {
        }
    });
    Write(L"sleep timer: faded out and paused playback");
}

void SetSleepTimer(int minutes) {
    if (WrongThread()) return;
    try {
        if (g.sleepTimer) g.sleepTimer.Stop();
        StopFade();
        g.sleepMinutes = 0;
        if (minutes <= 0) return;
        if (!g.dispatcher) g.dispatcher = mud::DispatcherQueue::GetForCurrentThread();
        if (!g.sleepTimer) {
            g.sleepTimer = g.dispatcher.CreateTimer();
            g.sleepTimer.IsRepeating(false);
            g.sleepTimer.Tick([](auto&&, auto&&) {  // kFadeSeconds before the end: start turning the volume down
                try {
                    auto player = amp::Player::Current();
                    auto state = player ? player.PlayerState() : nullptr;
                    if (!state || !state.IsPlaying()) {
                        g.sleepMinutes = 0;
                        return;
                    }
                    g.fadeFrom = state.Volume();
                    g.fadeStep = 0;
                    if (!g.fadeTimer) {
                        g.fadeTimer = g.dispatcher.CreateTimer();
                        g.fadeTimer.Interval(std::chrono::seconds(1));
                        g.fadeTimer.Tick([](auto&&, auto&&) {
                            try {
                                FadeStep();
                            } catch (winrt::hresult_error const& e) {
                                Fail(L"sleep fade", e);
                                StopFade();
                            } catch (...) {
                            }
                        });
                    }
                    g.fadeTimer.Start();
                    Write(L"sleep timer: fading out from volume %.2f", g.fadeFrom);
                } catch (winrt::hresult_error const& e) {
                    Fail(L"sleep timer", e);
                } catch (...) {
                }
            });
        }
        g.sleepTimer.Interval(std::chrono::seconds(minutes * 60 - kFadeSeconds));
        g.sleepTimer.Start();
        g.sleepMinutes = minutes;
        Write(L"sleep timer: pausing in %d minute(s)", minutes);
    } catch (winrt::hresult_error const& e) {
        Fail(L"sleep timer", e);
    }
}

int SleepMinutes() { return g.sleepMinutes; }

void SetSpeed(double rate) {
    if (WrongThread()) return;
    try {
        auto player = amp::Player::Current();
        if (!player) return;
        if (g.originalRate <= 0) {
            auto state = player.PlayerState();
            g.originalRate = state && state.TargetPlayRate() > 0 ? state.TargetPlayRate() : 1.0;
        }
        player.SetTargetPlayRateAsync(rate);
        Write(L"playback speed %.2fx", rate);
    } catch (winrt::hresult_error const& e) {
        Fail(L"playback speed", e);
    }
}

double Speed() {
    try {
        auto player = amp::Player::Current();
        auto state = player ? player.PlayerState() : nullptr;
        return state && state.TargetPlayRate() > 0 ? state.TargetPlayRate() : 1.0;
    } catch (...) {
        return 1.0;
    }
}

std::wstring ArtworkUri() {
    try {
        auto player = amp::Player::Current();
        auto now = player ? player.NowPlayingItem() : nullptr;
        auto art = now ? now.Artwork() : nullptr;
        if (!art || !art.Uri()) return {};
        std::wstring uri(art.Uri().RawUri());  // Apple's URLs are templates: .../{w}x{h}{c}.{f}
        for (auto [from, to] : {std::pair{L"{w}", L"1200"}, {L"{h}", L"1200"}, {L"{c}", L"bb"}, {L"{f}", L"jpg"},
                                {L"%7Bw%7D", L"1200"}, {L"%7Bh%7D", L"1200"}, {L"%7Bc%7D", L"bb"}, {L"%7Bf%7D", L"jpg"}})
            for (size_t at; (at = uri.find(from)) != std::wstring::npos;) uri.replace(at, wcslen(from), to);
        return uri;
    } catch (...) {
        return {};
    }
}

muxm::ImageSource LargeArtwork(double size) {
    try {
        auto player = amp::Player::Current();
        auto now = player ? player.NowPlayingItem() : nullptr;
        auto art = now ? now.Artwork() : nullptr;
        return art ? winrt::AMP::UI::Views::UIBroker::GetImageSource(art, 1.0, size, size) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

// Declared in core.h (plain C++) for the engine.
void LogState() {
    Write(L"smart shuffle placement self-check: %s", NextSlotSelfCheck() ? L"ok" : L"FAILED");
    Write(L"visualizer self-check: %s", ot::viz::SelfCheck() && ot::vizlook::SelfCheck() ? L"ok" : L"FAILED");
    Write(L"song self-check: %s", ot::song::SelfCheck() ? L"ok" : L"FAILED");
    Write(L"extras self-check: %s", ot::extras::SelfCheck() ? L"ok" : L"FAILED");
    Write(L"discord self-check: %s", ot::discord::SelfCheck() ? L"ok" : L"FAILED");
    try {
        ot::extras::LogEq();
        auto player = amp::Player::Current();
        auto pq = amp::PlayQueue::Current();
        Write(L"player: Player %s, PlayQueue %s", player ? L"ok" : L"null", pq ? L"ok" : L"null");
        if (player) {
            if (auto now = player.NowPlayingItem())
                Write(L"player: now '%s' by '%s' (queue id %llu)", now.Name().c_str(), now.Artist().c_str(), now.PlayQueueItemID());
            if (auto state = player.PlayerState())
                Write(L"player: shuffle %d, can shuffle %d, rate %.2f", int(state.ShuffleMode()), int(state.CanShuffle()), state.TargetPlayRate());
        }
        const Queue q = ReadQueue();
        Write(L"queue: current %llu, %zu coming up, %zu Apple picks, %zu mixed in by Smart Shuffle", q.current,
              q.next.size(), q.autoplay.size(), g.ours.size());
    } catch (winrt::hresult_error const& e) {
        Fail(L"reading player state", e);
    }
}

void ToggleSmartShuffle() {
    if (g.thread == GetCurrentThreadId()) SetSmartShuffle(!g.smart);
}

}  // namespace ot::player
