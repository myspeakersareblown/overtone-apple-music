// Overtone playback features on Apple Music's own player (AMP.Services.Player / PlayQueue, a private WinRT
// API projected from the installed app's metadata):
//   - Smart Shuffle: one of Apple's own Autoplay picks after every three songs, marked with a dot
//   - sleep timer and playback speed
// Every call is guarded: if Apple changes these interfaces the feature logs it and switches itself off.
#include "pch.h"

#include "core.h"
#include "log.h"
#include "player.h"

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

constexpr int kEvery = 3;       // like Spotify: one recommendation after every three songs
constexpr size_t kLookahead = 12;  // only arrange the next dozen songs

// Four-point sparkle with a small companion star, 20x20 grid.
constexpr wchar_t kSparkle[] =
    L"M9,2 C9.5,6.3 11.7,8.5 16,9 C11.7,9.5 9.5,11.7 9,16 C8.5,11.7 6.3,9.5 2,9 C6.3,8.5 8.5,6.3 9,2 Z "
    L"M15.5,12.5 C15.7,14.1 16.4,14.8 18,15 C16.4,15.2 15.7,15.9 15.5,17.5 C15.3,15.9 14.6,15.2 13,15 "
    L"C14.6,14.8 15.3,14.1 15.5,12.5 Z";

struct Queue {
    uint64_t current = 0;
    std::vector<uint64_t> main, autoplay;
};

struct State {
    DWORD thread = 0;  // the UI thread that owns the transport bar
    mud::DispatcherQueue dispatcher{nullptr};
    muxc::Panel host{nullptr};
    muxc::Button button{nullptr};
    muxc::PathIcon icon{nullptr};
    mux::Shapes::Ellipse dot{nullptr};
    Color accent{255, 250, 45, 72};
    bool smart = false, busy = false, autoplayWasOn = true, shuffleWasOn = true;
    std::set<uint64_t> ours;  // queue items Smart Shuffle moved in
    uint64_t verify = 0;      // last moved item, checked on the next queue change
    int verifyWaits = 0;      // queue changes seen while `verify` was still in Autoplay
    amp::PlayQueue queue{nullptr};    // the queue subscribed to, from Attach until Detach
    winrt::event_token queueToken{};  // its EnginePlayQueueChanged
    mud::DispatcherQueueTimer sleepTimer{nullptr};
    int sleepMinutes = 0;
    double originalRate = 0;  // 0 = never changed
};
State g;  // touched only on the owning UI thread

bool WrongThread() { return g.thread && g.thread != GetCurrentThreadId(); }

void Fail(const wchar_t* what, winrt::hresult_error const& e) {
    Write(L"%s failed: 0x%08X %s", what, static_cast<unsigned>(e.code()), e.message().c_str());
}

Queue ReadQueue() {
    Queue q;
    auto pq = amp::PlayQueue::Current();
    if (!pq) return q;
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
            else if (kind == amp::PlayQueueSectionKind::NextMain) q.main.push_back(id);
            else if (kind == amp::PlayQueueSectionKind::NextAutoPlay) q.autoplay.push_back(id);
        }
    }
    return q;
}

bool Contains(const std::vector<uint64_t>& v, uint64_t id) { return std::find(v.begin(), v.end(), id) != v.end(); }

struct Move {
    uint64_t pick = 0, after = 0;  // pick == 0: nothing to do
};

// Where the next recommendation goes: after every kEvery songs (the current one counts), using the first
// Autoplay pick not already placed. Pure, so `overtone selftest` can check it.
Move NextMove(uint64_t current, const std::vector<uint64_t>& main, const std::vector<uint64_t>& autoplay,
              const std::set<uint64_t>& ours) {
    int run = ours.count(current) ? 0 : 1;
    const size_t n = std::min(main.size(), kLookahead);
    for (size_t i = 0; i < n; ++i) {
        if (ours.count(main[i])) { run = 0; continue; }
        if (++run < kEvery) continue;
        if (i + 1 < main.size() && ours.count(main[i + 1])) { run = 0; continue; }
        for (uint64_t a : autoplay)
            if (!ours.count(a)) return {a, main[i]};
        return {};
    }
    return {};
}

bool NextMoveSelfCheck() {
    const std::set<uint64_t> none, placed{9};
    const Move a = NextMove(1, {2, 3, 4, 5}, {9}, none);             // 1,2,3 then a pick
    const Move b = NextMove(1, {2, 3, 9, 4, 5, 6, 7}, {9, 8}, placed);  // next gap after 4,5,6
    const Move c = NextMove(1, {2}, {9}, none);                      // too few songs
    const Move d = NextMove(1, {2, 3, 4}, {}, none);                 // no Autoplay picks
    return a.pick == 9 && a.after == 3 && b.pick == 8 && b.after == 6 && !c.pick && !d.pick;
}

void UpdateButton(uint64_t current) {
    if (!g.button) return;
    g.icon.Foreground(muxm::SolidColorBrush(g.smart ? g.accent : Color{0xB3, 255, 255, 255}));
    g.dot.Fill(muxm::SolidColorBrush(g.accent));
    const bool recommended = g.smart && current && g.ours.count(current);
    g.dot.Visibility(recommended ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    muxc::ToolTipService::SetToolTip(g.button, winrt::box_value(recommended ? L"Smart Shuffle: recommended by Apple Music"
                                                              : g.smart       ? L"Smart Shuffle is on"
                                                                              : L"Smart Shuffle"));
}

void Arrange() {
    if (!g.smart || g.busy) return;
    try {
        const Queue q = ReadQueue();
        if (g.verify) {  // the last move must show up in the main queue under the same id
            if (Contains(q.main, g.verify) || q.current == g.verify) {
                g.verify = 0;
            } else if (Contains(q.autoplay, g.verify) && ++g.verifyWaits < 2) {
                return;  // give Apple one queue update to apply it
            } else {
                Write(L"smart shuffle: Apple did not move the song (or changed its queue id); turning off");
                ot::player::SetSmartShuffle(false);
                return;
            }
        }
        for (auto it = g.ours.begin(); it != g.ours.end();)  // forget songs that played or were removed
            it = (*it == q.current || Contains(q.main, *it)) ? std::next(it) : g.ours.erase(it);
        UpdateButton(q.current);

        const Move move = NextMove(q.current, q.main, q.autoplay, g.ours);
        if (!move.pick) {  // nothing to place yet; the next queue change brings us back
            static size_t lastLogged = SIZE_MAX;
            if (q.main.size() + q.autoplay.size() * 1000 != lastLogged) {
                lastLogged = q.main.size() + q.autoplay.size() * 1000;
                Write(L"smart shuffle: waiting (queue has %zu up next, %zu Autoplay picks)", q.main.size(), q.autoplay.size());
            }
            return;
        }
        const uint64_t pick = move.pick;
        auto pq = amp::PlayQueue::Current();
        if (!pq) return;
        g.ours.insert(pick);
        g.busy = true;
        auto op = pq.MovePlayQueueItemsAsync(winrt::single_threaded_vector<uint64_t>({pick}), move.after);
        op.Completed([pick](auto const&, wf::AsyncStatus status) {
            g.dispatcher.TryEnqueue([pick, status] {
                g.busy = false;
                if (!g.smart) {  // turned off while the move ran: the cleanup could not see this song yet
                    g.ours.erase(pick);
                    if (status == wf::AsyncStatus::Completed)
                        try {
                            if (auto queue = amp::PlayQueue::Current())
                                queue.DeletePlayQueueItemsAsync(winrt::single_threaded_vector<uint64_t>({pick}));
                        } catch (...) {
                        }
                    return;
                }
                if (status != wf::AsyncStatus::Completed) {
                    g.ours.erase(pick);
                    Write(L"smart shuffle: Apple refused to move an Autoplay pick (status %d); turning off", int(status));
                    ot::player::SetSmartShuffle(false);
                    return;
                }
                g.verify = pick;
                g.verifyWaits = 0;
                Arrange();
            });
        });
        Write(L"smart shuffle: moving Autoplay pick %llu after %llu", pick, move.after);
    } catch (winrt::hresult_error const& e) {
        g.busy = false;
        Fail(L"smart shuffle", e);
    }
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

}  // namespace

namespace ot::player {

void Attach(const mux::FrameworkElement& anyElementInWindow, const std::wstring& accent) {
    try {
        if (WrongThread()) return;
        Color c{};
        if (ot::ui::ParseColor(accent, c)) g.accent = c;
        if (g.button) {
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
        // Apple's PlayQueue only fills its sections while something listens to it (its queue panel does);
        // subscribe for as long as Overtone is attached so Smart Shuffle can read the queue at any time.
        if (auto pq = amp::PlayQueue::Current(); pq && !g.queue) {
            g.queueToken = pq.EnginePlayQueueChanged([](auto&&, auto&&) {
                if (g.dispatcher) g.dispatcher.TryEnqueue([] { Arrange(); });
            });
            g.queue = pq;
        }
        UpdateButton(0);
        Write(L"Smart Shuffle button added next to shuffle");
    } catch (winrt::hresult_error const& e) {
        Fail(L"adding the Smart Shuffle button", e);
    }
}

void Detach() {
    if (WrongThread()) return;
    SetSmartShuffle(false);
    SetSleepTimer(0);
    try {
        if (g.queue) g.queue.EnginePlayQueueChanged(g.queueToken);
    } catch (...) {
    }
    g.queue = nullptr;
    g.queueToken = {};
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
            g.autoplayWasOn = pq.AutoPlayEnabled();
            if (!g.autoplayWasOn) pq.SetAutoPlayEnabledAsync(true);
            auto state = player.PlayerState();
            g.shuffleWasOn = state && state.ShuffleMode() != ampm::ShuffleMode::Off;
            if (!g.shuffleWasOn && state && state.CanShuffle()) player.SetShuffleModeAsync(ampm::ShuffleMode::Tracks);
            g.smart = true;
            Write(L"smart shuffle on (Autoplay was %s, shuffle was %s)", g.autoplayWasOn ? L"on" : L"off", g.shuffleWasOn ? L"on" : L"off");
            Arrange();
        } else {
            g.smart = false;
            g.busy = false;
            g.verify = 0;
            std::vector<uint64_t> added;
            for (uint64_t id : ReadQueue().main)
                if (g.ours.count(id)) added.push_back(id);
            const size_t removed = added.size();
            if (!added.empty()) pq.DeletePlayQueueItemsAsync(winrt::single_threaded_vector(std::move(added)));
            if (!g.autoplayWasOn) pq.SetAutoPlayEnabledAsync(false);
            if (!g.shuffleWasOn) player.SetShuffleModeAsync(ampm::ShuffleMode::Off);
            g.ours.clear();
            Write(L"smart shuffle off (removed %zu added song(s))", removed);
        }
        UpdateButton(0);
    } catch (winrt::hresult_error const& e) {
        g.smart = false;
        Fail(L"smart shuffle", e);
        UpdateButton(0);
    }
}

void SetSleepTimer(int minutes) {
    if (WrongThread()) return;
    try {
        if (g.sleepTimer) g.sleepTimer.Stop();
        g.sleepMinutes = 0;
        if (minutes <= 0) return;
        if (!g.dispatcher) g.dispatcher = mud::DispatcherQueue::GetForCurrentThread();
        if (!g.sleepTimer) {
            g.sleepTimer = g.dispatcher.CreateTimer();
            g.sleepTimer.IsRepeating(false);
            g.sleepTimer.Tick([](auto&&, auto&&) {
                g.sleepMinutes = 0;
                try {
                    if (auto player = amp::Player::Current()) player.PauseAsync();
                    Write(L"sleep timer: paused playback");
                } catch (winrt::hresult_error const& e) {
                    Fail(L"sleep timer", e);
                }
            });
        }
        g.sleepTimer.Interval(std::chrono::minutes(minutes));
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
    Write(L"smart shuffle placement self-check: %s", NextMoveSelfCheck() ? L"ok" : L"FAILED");
    try {
        auto player = amp::Player::Current();
        auto pq = amp::PlayQueue::Current();
        Write(L"player: Player %s, PlayQueue %s", player ? L"ok" : L"null", pq ? L"ok" : L"null");
        if (player) {
            if (auto now = player.NowPlayingItem())
                Write(L"player: now '%s' by '%s' (queue id %llu), artwork %s", now.Name().c_str(), now.Artist().c_str(),
                      now.PlayQueueItemID(), ArtworkUri().c_str());
            if (auto state = player.PlayerState())
                Write(L"player: shuffle %d, can shuffle %d, rate %.2f", int(state.ShuffleMode()), int(state.CanShuffle()), state.TargetPlayRate());
        }
        if (pq) {
            const Queue q = ReadQueue();
            Write(L"queue: current %llu, %zu up next, %zu autoplay; autoplay supported %d enabled %d active %d", q.current,
                  q.main.size(), q.autoplay.size(), int(pq.AutoPlaySupported()), int(pq.AutoPlayEnabled()), int(pq.AutoPlayActive()));
        }
    } catch (winrt::hresult_error const& e) {
        Fail(L"reading player state", e);
    }
}

void ToggleSmartShuffle() {
    if (g.thread == GetCurrentThreadId()) SetSmartShuffle(!g.smart);
}

}  // namespace ot::player
