#include "pch.h"

#include <atomic>
#include <fstream>

#include "core.h"
#include "extras.h"
#include "log.h"
#include "player.h"
#include "song.h"
#include "vizview.h"

namespace amp = winrt::AMP::Services;
namespace ampm = winrt::AMP::Services::CommonModels;
namespace ampc = winrt::AMP::UI::Controls;
namespace ampv = winrt::AMP::UI::Views;
namespace muco = winrt::Microsoft::UI::Composition;
using winrt::Windows::UI::Color;
namespace wf = winrt::Windows::Foundation;
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace muxd = winrt::Microsoft::UI::Xaml::Data;
namespace muxm = winrt::Microsoft::UI::Xaml::Media;
namespace mud = winrt::Microsoft::UI::Dispatching;
using ot::log::Write;

namespace {

struct State {
    mud::DispatcherQueue dispatcher{nullptr};  // kept after detach: events may still be on their way
    bool attached = false;
    winrt::Microsoft::UI::WindowId window{};
    mux::XamlRoot root{nullptr};

    amp::Player player{nullptr};
    muxd::INotifyPropertyChanged playState{nullptr};  // Apple swaps this object; hooked again when it does
    winrt::event_token playerToken{}, stateToken{}, errorToken{};
    std::atomic<bool> queued{false};
    std::mutex lock;
    uint64_t song = 0;
    std::set<std::wstring> seen;  // property names already logged

    mud::DispatcherQueueTimer stuckTimer{nullptr};
    uint64_t stuckSong = 0;
    int64_t stuckAt = 0;
    int32_t error = 0;
    muxc::InfoBar bar{nullptr};
    muxc::Panel barHost{nullptr};
    mud::DispatcherQueueTimer barTimer{nullptr};

    muxc::Panel menuHost{nullptr};
    muxc::Button menuButton{nullptr};
    mux::FrameworkElement controls{nullptr};  // Apple's control holding the buttons
    winrt::event_token controlsToken{};
    std::vector<std::pair<mux::FrameworkElement, wf::IInspectable>> widths;  // each button and its own local width
    muxc::MenuFlyoutItem title{nullptr}, add{nullptr}, download{nullptr}, lyrics{nullptr}, progress{nullptr};

    muxc::Panel driftHost{nullptr};
    muxc::Border drift{nullptr};
    std::vector<std::pair<muco::CompositionColorGradientStop, muco::CompositionColorGradientStop>> glows;  // middle, edge
    Color glowColors[2]{{255, 250, 45, 72}, {255, 250, 45, 72}};
};
// Never destroyed: it holds Apple Music objects, which must not be released while the process exits.
State& g = *new State();

void Fail(const wchar_t* what, winrt::hresult_error const& e) {
    Write(L"%s failed: 0x%08X %s", what, static_cast<unsigned>(e.code()), e.message().c_str());
}

template <typename F>
void Guard(const wchar_t* what, F work) {
    try {
        work();
    } catch (winrt::hresult_error const& e) {
        Fail(what, e);
    } catch (...) {
    }
}

template <typename F>
void OnUi(const wchar_t* what, F work) {  // from any thread
    if (g.dispatcher) g.dispatcher.TryEnqueue([what, work] { if (g.attached) Guard(what, work); });
}

mud::DispatcherQueueTimer Once(std::chrono::seconds after, void (*work)()) {
    auto timer = g.dispatcher.CreateTimer();
    timer.IsRepeating(false);
    timer.Interval(after);
    timer.Tick([work](auto&&, auto&&) { Guard(L"song timer", work); });
    return timer;
}

ampm::NowPlayingItem Now() {
    auto player = amp::Player::Current();
    return player ? player.NowPlayingItem() : nullptr;
}

ampm::ContentDescriptor Descriptor() {
    auto driven = Now().try_as<ampm::IContentDescriptorDriven>();
    return driven ? driven.ContentDescriptor() : nullptr;
}

int64_t Position(const ampm::NowPlayingItem& now) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(now.CurrentPosition()).count();
}

// ---------------------------------------------------------------- moving colours behind the lyrics

void TintDrift() {
    for (size_t i = 0; i < g.glows.size(); ++i) {
        const Color c = g.glowColors[i];
        g.glows[i].first.Color({28, c.R, c.G, c.B});  // faint: the lyrics stay readable in every theme
        g.glows[i].second.Color({0, c.R, c.G, c.B});
    }
}

void CloseDrift() {
    Guard(L"removing the moving colours", [] {
        uint32_t index = 0;
        if (g.driftHost && g.drift && g.driftHost.Children().IndexOf(g.drift, index)) g.driftHost.Children().RemoveAt(index);
    });
    g.drift = nullptr;
    g.driftHost = nullptr;
    g.glows.clear();
}

// Two soft glows wandering over the pane's own colour. They run on the compositor, not on the UI thread.
void OpenDrift() {
    if (g.drift || !g.root) return;
    auto split = ot::ui::FindNamed(g.root.Content(), L"ContentSplitView").try_as<muxc::SplitView>();
    auto pane = split ? ot::ui::FindNamed(split, L"PaneRoot").try_as<muxc::Grid>() : nullptr;
    if (!pane) return Write(L"moving colours: no lyrics pane found");
    muxc::Border host;
    host.IsHitTestVisible(false);
    const auto pad = pane.Padding();
    host.Margin({-pad.Left, -pad.Top, -pad.Right, -pad.Bottom});
    muxc::Grid::SetColumnSpan(host, 16);
    muxc::Grid::SetRowSpan(host, 16);
    auto compositor = mux::Hosting::ElementCompositionPreview::GetElementVisual(host).Compositor();
    auto all = compositor.CreateContainerVisual();
    all.RelativeSizeAdjustment({1, 1});
    all.Clip(compositor.CreateInsetClip());
    const winrt::Windows::Foundation::Numerics::float3 paths[2][3] = {{{-0.8f, -0.3f, 0}, {0.0f, 0.2f, 0}, {-0.5f, 0.5f, 0}},
                                                                      {{0.0f, 0.5f, 0}, {-0.8f, 0.3f, 0}, {-0.1f, -0.3f, 0}}};
    for (int i = 0; i < 2; ++i) {
        auto middle = compositor.CreateColorGradientStop(), edge = compositor.CreateColorGradientStop();
        edge.Offset(1);
        auto brush = compositor.CreateRadialGradientBrush();
        brush.ColorStops().Append(middle);
        brush.ColorStops().Append(edge);
        g.glows.push_back({middle, edge});
        auto glow = compositor.CreateSpriteVisual();
        glow.Brush(brush);
        glow.RelativeSizeAdjustment({1.8f, 0.9f});
        auto wander = compositor.CreateVector3KeyFrameAnimation();
        for (int k = 0; k < 4; ++k) wander.InsertKeyFrame(k / 3.0f, paths[i][k % 3]);
        wander.Duration(std::chrono::seconds(i ? 31 : 23));
        wander.IterationBehavior(muco::AnimationIterationBehavior::Forever);
        glow.StartAnimation(L"RelativeOffsetAdjustment", wander);
        all.Children().InsertAtTop(glow);
    }
    TintDrift();
    mux::Hosting::ElementCompositionPreview::SetElementChildVisual(host, all);
    pane.Children().InsertAt(0, host);  // first: behind the lyrics
    g.driftHost = pane;
    g.drift = host;
}

// ---------------------------------------------------------------- a song that won't play

void CloseBar() {
    if (g.barTimer) g.barTimer.Stop();
    uint32_t index = 0;
    if (g.barHost && g.bar && g.barHost.Children().IndexOf(g.bar, index)) g.barHost.Children().RemoveAt(index);
    g.bar = nullptr;
    g.barHost = nullptr;
}

bool Offline() {
    using namespace winrt::Windows::Networking::Connectivity;
    auto profile = NetworkInformation::GetInternetConnectionProfile();
    return !profile || profile.GetNetworkConnectivityLevel() < NetworkConnectivityLevel::ConstrainedInternetAccess;
}

std::wstring Reason(bool offline, int32_t error) {
    if (offline) return L"Your PC isn't connected to the internet.";
    return L"Apple Music couldn't play it (error " + std::to_wstring(error) + L"). The song may be unavailable, or Apple's servers may be having trouble.";
}

// Apple Music retries a failed song by itself, so only speak up when it is still stuck a few seconds later.
void CheckStuck() {
    auto now = Now();
    if (!now || now.PlayQueueItemID() != g.stuckSong || std::abs(Position(now) - g.stuckAt) > 1000) return;
    auto host = ot::ui::FindNamed(g.root.Content(), L"PageRoot").try_as<muxc::Panel>();
    if (!host) host = g.root.Content().try_as<muxc::Panel>();
    if (!host) return;
    CloseBar();
    muxc::InfoBar bar;
    bar.Severity(muxc::InfoBarSeverity::Error);
    bar.Title(L"\"" + now.Name() + L"\" won't play");
    bar.Message(Reason(Offline(), g.error));
    muxc::Button skip;
    skip.Content(winrt::box_value(L"Skip song"));
    skip.Click([](auto&&, auto&&) {
        Guard(L"skipping the stuck song", [] {
            CloseBar();
            // it may have moved on by itself since
            if (auto item = Now(); item && item.PlayQueueItemID() == g.stuckSong) amp::Player::Current().SkipNextAsync();
        });
    });
    bar.ActionButton(skip);
    bar.MaxWidth(620);
    bar.Margin({24, 0, 24, 28});
    bar.HorizontalAlignment(mux::HorizontalAlignment::Center);
    bar.VerticalAlignment(mux::VerticalAlignment::Bottom);
    muxc::Grid::SetColumnSpan(bar, 16);
    muxc::Grid::SetRowSpan(bar, 16);
    muxc::Canvas::SetZIndex(bar, 100);
    bar.CloseButtonClick([](auto&&, auto&&) { Guard(L"closing the message", CloseBar); });
    bar.IsOpen(true);
    host.Children().Append(bar);
    g.bar = bar;
    g.barHost = host;
    if (!g.barTimer) g.barTimer = Once(std::chrono::seconds(20), CloseBar);
    g.barTimer.Start();
    Write(L"playback error %d: told the user", g.error);
}

void OnError(int32_t error) {
    Write(L"playback error %d", error);
    auto now = Now();
    if (!now) return;
    g.stuckSong = now.PlayQueueItemID();
    g.stuckAt = Position(now);
    g.error = error;
    if (!g.stuckTimer) g.stuckTimer = Once(std::chrono::seconds(6), CheckStuck);
    g.stuckTimer.Stop();
    g.stuckTimer.Start();
}

// ---------------------------------------------------------------- Apple's change events

void Changed(winrt::hstring const& name);

void HookState() {
    auto state = g.player ? g.player.PlayerState().try_as<muxd::INotifyPropertyChanged>() : nullptr;
    if (state == g.playState) return;
    if (g.playState) g.playState.PropertyChanged(g.stateToken);
    g.playState = state;
    if (state) g.stateToken = state.PropertyChanged([](auto&&, muxd::PropertyChangedEventArgs const& e) { Guard(L"player event", [&] { Changed(e ? e.PropertyName() : winrt::hstring{}); }); });
}

void Refresh() {
    HookState();
    ot::extras::SongChanged();
    ot::ui::SongChanged();
    if (auto now = Now(); now && now.PlayQueueItemID() != g.song) {
        g.song = now.PlayQueueItemID();
        ot::vizview::SongChanged();
    }
}

void Changed(winrt::hstring const& name) {  // any thread
    {
        std::lock_guard hold(g.lock);
        if (g.seen.size() < 40 && g.seen.insert(std::wstring(name)).second) Write(L"Apple Music announces '%s'", name.c_str());
    }
    if (g.queued.exchange(true)) return;  // several come at once: look once
    if (!g.dispatcher.TryEnqueue([] {
            g.queued = false;
            if (g.attached) Guard(L"song change", Refresh);
        }))
        g.queued = false;
}

void Unhook() {
    Guard(L"unhooking the player", [] {
        if (g.playState) g.playState.PropertyChanged(g.stateToken);
        if (g.player) {
            g.player.PlaybackError(g.errorToken);
            g.player.as<muxd::INotifyPropertyChanged>().PropertyChanged(g.playerToken);
        }
    });
    g.playState = nullptr;
    g.player = nullptr;
}

void Hook() {
    g.player = amp::Player::Current();
    if (!g.player) return;
    g.errorToken = g.player.PlaybackError([](auto&&, amp::PlaybackErrorEventArgs const& e) {
        const int32_t error = e.ErrorCode;
        OnUi(L"playback error", [error] { OnError(error); });
    });
    g.playerToken = g.player.as<muxd::INotifyPropertyChanged>().PropertyChanged(
        [](auto&&, muxd::PropertyChangedEventArgs const& e) { Guard(L"player event", [&] { Changed(e ? e.PropertyName() : winrt::hstring{}); }); });
    HookState();
}

// ---------------------------------------------------------------- the "This song" menu

// Apple's own icon by its SF Symbols name, in Apple's icon font; a Windows icon if that fails.
muxc::FontIcon Icon(const wchar_t* symbol, const wchar_t* windows, const muxm::FontFamily& apple) {
    muxc::FontIcon icon;
    icon.FontSize(16);
    winrt::hstring glyph;
    if (apple) Guard(L"Apple icon", [&] {
        glyph = winrt::unbox_value_or<winrt::hstring>(
            ampc::SFSymbolToUnicodeConverter().Convert(winrt::box_value(symbol), winrt::xaml_typename<winrt::hstring>(), nullptr, L""), L"");
    });
    if (glyph.empty()) {
        icon.FontFamily(muxm::FontFamily(L"Segoe Fluent Icons"));
        icon.Glyph(windows);
    } else {
        icon.FontFamily(apple);
        icon.Glyph(glyph);
    }
    return icon;
}

// Hands Apple Music one of its own actions, the same as picking it from Apple's menu.
template <typename F>
void Dispatch(const wchar_t* what, F make) {
    Guard(what, [&] {
        auto song = Descriptor();
        auto action = song ? make(song) : nullptr;
        if (!action) return Write(L"%s: Apple Music gave no action", what);
        ampv::UIBroker::GlobalDispatchActionAsync(action);
        Write(L"%s: asked Apple Music", what);
    });
}

std::wstring CleanFileName(std::wstring name) {
    for (auto& c : name)
        if (c < 32 || wcschr(L"\\/:*?\"<>|", c)) c = L'_';
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    return name.empty() ? L"Lyrics" : name.substr(0, 120);
}

winrt::fire_and_forget SaveLyrics() {
    try {
        auto now = Now();
        auto info = now ? now.LyricsInfo() : nullptr;
        // read everything first: the song may change while the dialog is open
        const std::wstring text = info ? ot::extras::LyricsFile(std::wstring(info.GetTTML()), std::wstring(now.Name()), std::wstring(now.Artist())) : L"";
        if (text.empty()) co_return;
        winrt::Microsoft::Windows::Storage::Pickers::FileSavePicker picker(g.window);
        picker.SuggestedFileName(CleanFileName(std::wstring(now.Name())));
        picker.DefaultFileExtension(L".lrc");
        picker.FileTypeChoices().Insert(L"Synced lyrics", winrt::single_threaded_vector<winrt::hstring>({L".lrc"}));
        auto picked = co_await picker.PickSaveFileAsync();
        if (!picked || picked.Path().empty()) co_return;
        std::ofstream file(std::filesystem::path(std::wstring(picked.Path())), std::ios::binary);
        file << winrt::to_string(text);
        file.close();
        Write(L"lyrics file: %s", file ? L"saved" : L"could not be written");
    } catch (winrt::hresult_error const& e) {
        Fail(L"saving the lyrics", e);
    } catch (...) {
    }
}

void ShowLyricsItem() {
    auto now = Now();
    auto info = now ? now.LyricsInfo() : nullptr;
    const bool synced = info && info.HaveLyrics() && !ot::extras::LyricsFile(std::wstring(info.GetTTML()), L"", L"").empty();
    g.lyrics.IsEnabled(synced);
    g.lyrics.Text(synced ? L"Save lyrics..." : L"No synced lyrics to save");
}

void FillMenu() {
    auto now = Now();
    auto song = now ? Descriptor() : nullptr;
    g.title.Text(now ? now.Name() : L"Nothing is playing");
    const bool owned = song && (song.HasLocalLibraryIdentifiers() || song.HasCloudLibraryIdentifiers());
    g.add.IsEnabled(song && !owned);
    g.add.Text(owned ? L"In your library" : L"Add to library");
    g.download.IsEnabled(song != nullptr);
    ShowLyricsItem();
    if (now && !(now.LyricsInfo() && now.LyricsInfo().HaveLyrics()))  // Apple loads lyrics only when asked
        amp::Player::Current().GetNowPlayingLyricsAsync(ampm::LyricsSource::Any).Completed(
            [](auto&&, auto&&) { OnUi(L"lyrics item", [] { if (g.lyrics) ShowLyricsItem(); }); });
    auto provider = ampv::UIBroker::ServiceProvider();
    auto activity = provider ? provider.ActivityService() : nullptr;
    const bool busy = activity && activity.ActiveCount() > 0;
    g.progress.Visibility(busy ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    if (busy) g.progress.Text(activity.Label() + (activity.SecondaryLabel().empty() ? L"" : L"  " + activity.SecondaryLabel()));
}

// Apple's buttons are 40 wide and its row has room for six. Share the room between all of them, Overtone's two
// included, or the outer ones hang over the edge.
void FitButtons() {
    if (!g.menuHost || !g.controls) return;
    auto cell = muxm::VisualTreeHelper::GetParent(g.controls).try_as<mux::FrameworkElement>();
    const auto margin = g.controls.Margin();
    const double room = cell ? cell.ActualWidth() - margin.Left - margin.Right : 0;
    const uint32_t count = g.menuHost.Children().Size();
    if (room <= 0 || !count) return;
    const double each = std::clamp(std::floor(room / count), 28.0, 40.0);
    if (g.widths.empty())
        for (auto const& child : g.menuHost.Children())
            if (auto button = child.try_as<mux::FrameworkElement>()) g.widths.emplace_back(button, button.ReadLocalValue(mux::FrameworkElement::WidthProperty()));
    for (auto& [button, local] : g.widths)
        if (button.Width() != each) button.Width(each);
}

void AddSongMenu(const mux::FrameworkElement& shuffle) {
    auto host = muxm::VisualTreeHelper::GetParent(shuffle).try_as<muxc::Panel>();
    if (!host) return;
    auto apple = ot::ui::FindNamed(shuffle, L"ShuffleButtonIcon").try_as<muxc::FontIcon>();
    const muxm::FontFamily font = apple ? apple.FontFamily() : nullptr;
    auto item = [&](const wchar_t* text, const wchar_t* symbol, const wchar_t* windows) {
        muxc::MenuFlyoutItem x;
        x.Text(text);
        if (symbol) x.Icon(Icon(symbol, windows, font));
        return x;
    };
    g.title = item(L"", nullptr, nullptr);
    g.title.IsEnabled(false);
    g.add = item(L"Add to library", L"plus", L"\uE710");
    g.add.Click([](auto&&, auto&&) {
        Dispatch(L"add to library", [](auto const& song) { return wf::IInspectable(ampm::ActionHelper::CreateAddToLibraryAction(song)); });
    });
    g.download = item(L"Download", L"arrow.down.circle", L"\uE896");
    g.download.Click([](auto&&, auto&&) {
        Dispatch(L"download", [](auto const& song) { return wf::IInspectable(ampm::ActionHelper::CreateDownloadAction(song)); });
    });
    g.lyrics = item(L"Save lyrics...", L"quote.bubble", L"\uE74E");
    g.lyrics.Click([](auto&&, auto&&) { SaveLyrics(); });
    g.progress = item(L"", nullptr, nullptr);
    g.progress.IsEnabled(false);
    muxc::MenuFlyout menu;
    for (muxc::MenuFlyoutItemBase x : {muxc::MenuFlyoutItemBase(g.title), muxc::MenuFlyoutItemBase(muxc::MenuFlyoutSeparator()),
                                       muxc::MenuFlyoutItemBase(g.add), muxc::MenuFlyoutItemBase(g.download),
                                       muxc::MenuFlyoutItemBase(g.lyrics), muxc::MenuFlyoutItemBase(g.progress)})
        menu.Items().Append(x);
    menu.Opening([](auto&&, auto&&) { Guard(L"song menu", FillMenu); });

    muxc::Button button;
    button.Name(L"OvertoneSongMenu");
    button.Width(shuffle.ActualWidth() > 0 ? shuffle.ActualWidth() : 40);
    button.Height(shuffle.ActualHeight() > 0 ? shuffle.ActualHeight() : 40);
    button.Padding({0, 0, 0, 0});
    button.CornerRadius({20, 20, 20, 20});
    button.BorderThickness({0, 0, 0, 0});
    button.Background(muxm::SolidColorBrush(winrt::Windows::UI::Color{0, 0, 0, 0}));
    button.Content(Icon(L"ellipsis.circle", L"\uE712", font));
    button.Flyout(menu);
    mux::Automation::AutomationProperties::SetName(button, L"This song");
    muxc::ToolTipService::SetToolTip(button, winrt::box_value(L"This song"));
    host.Children().Append(button);
    g.menuHost = host;
    g.menuButton = button;
    for (mux::DependencyObject at = host; at && !g.controls; at = muxm::VisualTreeHelper::GetParent(at))
        if (auto part = at.try_as<mux::FrameworkElement>(); part && part.Name() == L"TransportControl") g.controls = part;
    if (auto cell = g.controls ? muxm::VisualTreeHelper::GetParent(g.controls).try_as<mux::FrameworkElement>() : nullptr)
        g.controlsToken = cell.SizeChanged([](auto&&, auto&&) { Guard(L"fitting the buttons", FitButtons); });
    FitButtons();
    Write(L"player bar: %zu buttons, %.0f wide each", g.widths.size(), button.Width());
}

void RemoveSongMenu() {
    if (auto cell = g.controls ? muxm::VisualTreeHelper::GetParent(g.controls).try_as<mux::FrameworkElement>() : nullptr) cell.SizeChanged(g.controlsToken);
    for (auto& [button, local] : g.widths) {
        if (local == mux::DependencyProperty::UnsetValue()) button.ClearValue(mux::FrameworkElement::WidthProperty());
        else button.SetValue(mux::FrameworkElement::WidthProperty(), local);
    }
    g.widths.clear();
    g.controls = nullptr;
    uint32_t index = 0;
    if (g.menuHost && g.menuButton && g.menuHost.Children().IndexOf(g.menuButton, index)) g.menuHost.Children().RemoveAt(index);
    g.menuHost = nullptr;
    g.menuButton = nullptr;
    g.title = g.add = g.download = g.lyrics = g.progress = nullptr;
}

}  // namespace

namespace ot::song {

void Attach(const mux::FrameworkElement& shuffle, winrt::Microsoft::UI::WindowId mainWindow) {
    if (g.attached) return;
    g.dispatcher = mud::DispatcherQueue::GetForCurrentThread();
    g.window = mainWindow;
    g.root = shuffle.XamlRoot();
    g.attached = true;
    Guard(L"following the player", Hook);
    Guard(L"song menu", [&] { AddSongMenu(shuffle); });
    if (ot::core::IniValue(L"art-background", L"0") == L"1") SetMovingColors(true);
}

void Detach() {
    if (!g.attached) return;
    g.attached = false;
    Unhook();
    if (g.stuckTimer) g.stuckTimer.Stop();
    Guard(L"closing the message", CloseBar);
    Guard(L"song menu", RemoveSongMenu);
    CloseDrift();
    g.root = nullptr;
}

bool MovingColors() { return g.drift != nullptr; }

void SetMovingColors(bool on) {
    if (on) Guard(L"moving colours", OpenDrift);
    if (!g.drift || !on) CloseDrift();  // switched off, or it failed half-way
    ot::core::SetIniValue(L"art-background", on ? L"1" : L"0");
    Write(L"moving colours %s", g.drift ? L"on" : L"off");
}

void SetTheme(Color accent, Color second) {
    g.glowColors[0] = accent;
    g.glowColors[1] = second;
    Guard(L"moving colours", TintDrift);
}

bool SelfCheck() {
    return CleanFileName(L"AC/DC: \"T.N.T.\" ") == L"AC_DC_ _T.N.T._" && CleanFileName(L" . ") == L"Lyrics" &&
           Reason(true, 5).find(L"internet") != std::wstring::npos && Reason(false, -42).find(L"-42") != std::wstring::npos;
}

}  // namespace ot::song
