#include "pch.h"

#include "core.h"
#include "log.h"
#include "player.h"
#include "vizlook.h"
#include "vizview.h"

namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace muxm = winrt::Microsoft::UI::Xaml::Media;
namespace mud = winrt::Microsoft::UI::Dispatching;
namespace muw = winrt::Microsoft::UI::Windowing;
namespace muco = winrt::Microsoft::UI::Composition;
using winrt::Windows::UI::Color;
using ot::log::Write;
using ot::vizlook::Piece;
using ot::vizlook::Rgb;

namespace {

struct View {  // one place it is drawn
    mux::FrameworkElement host{nullptr};
    muco::ContainerVisual shapes{nullptr};
    std::vector<muco::SpriteVisual> sprites;
    std::vector<Piece> drawn;  // what each sprite shows now: only changes are sent
    std::vector<muco::CompositionColorBrush> brushes;
    std::vector<Rgb> painted;
    float padX = 0, padY = 0, least = 0;
};

struct State {
    mux::FrameworkElement anchor{nullptr};
    muxc::Grid transport{nullptr};
    View bar, floating;
    mux::Window window{nullptr};
    winrt::Windows::Graphics::RectInt32 place{};
    mud::DispatcherQueueTimer timer{nullptr}, albumTimer{nullptr}, openTimer{nullptr}, safeTimer{nullptr};
    ot::viz::Bars shown{}, peaks{};
    float turn = 0;  // the rainbow's movement
    std::wstring style = L"bars", colors = L"theme";
    std::vector<Rgb> theme{{0.98f, 0.18f, 0.28f}}, album;
    muxm::Brush background{nullptr};
};
// Never destroyed: it holds WinUI objects, which must not be released while the process exits.
State& g = *new State();

template <typename F>
void Guard(const wchar_t* what, F work) {
    try {
        work();
    } catch (winrt::hresult_error const& e) {
        Write(L"%s failed: 0x%08X %s", what, static_cast<unsigned>(e.code()), e.message().c_str());
    } catch (...) {
    }
}

mud::DispatcherQueueTimer Once(int ms, void (*work)()) {
    auto timer = mud::DispatcherQueue::GetForCurrentThread().CreateTimer();
    timer.IsRepeating(false);
    timer.Interval(std::chrono::milliseconds(ms));
    timer.Tick([work](auto&&, auto&&) { Guard(L"visualizer", work); });
    return timer;
}

void Draw(View& v) {
    if (!v.host || !v.shapes) return;
    const float width = float(v.host.ActualWidth()) - 2 * v.padX, height = float(v.host.ActualHeight()) - 2 * v.padY;
    const auto pieces = ot::vizlook::Shapes(g.style, g.shown, g.peaks, width, height, v.least);
    auto compositor = v.shapes.Compositor();
    if (v.brushes.empty())
        for (int i = 0; i < ot::viz::kBars; ++i) {
            v.brushes.push_back(compositor.CreateColorBrush());
            v.painted.push_back({-1, -1, -1});
        }
    const auto& own = g.colors == L"album" && !g.album.empty() ? g.album : g.theme;
    for (int i = 0; i < ot::viz::kBars; ++i) {
        const Rgb c = ot::vizlook::ColorAt(g.colors, own, i / float(ot::viz::kBars - 1), g.turn);
        if (c == v.painted[i]) continue;
        v.painted[i] = c;
        v.brushes[i].Color({255, uint8_t(c.r * 255), uint8_t(c.g * 255), uint8_t(c.b * 255)});
    }
    if (pieces.size() != v.sprites.size()) {  // another style or another size
        v.shapes.Children().RemoveAll();
        v.sprites.clear();
        v.drawn.clear();
        for (auto const& p : pieces) {
            auto sprite = compositor.CreateSpriteVisual();
            sprite.Brush(v.brushes[p.color]);
            v.shapes.Children().InsertAtTop(sprite);
            v.sprites.push_back(sprite);
            v.drawn.push_back({-1, -1, -1, -1, 0, 0, 0, -1, p.color});
        }
    }
    for (size_t i = 0; i < pieces.size(); ++i) {
        const Piece& p = pieces[i];
        Piece& was = v.drawn[i];
        if (p == was) continue;
        auto& sprite = v.sprites[i];
        if (p.x != was.x || p.y != was.y) sprite.Offset({v.padX + p.x, v.padY + p.y, 0});
        if (p.w != was.w || p.h != was.h) sprite.Size({p.w, p.h});
        if (p.pivotX != was.pivotX || p.pivotY != was.pivotY) sprite.CenterPoint({p.pivotX, p.pivotY, 0});
        if (p.angle != was.angle) sprite.RotationAngle(p.angle);
        if (p.opacity != was.opacity) sprite.Opacity(p.opacity);
        if (p.color != was.color) sprite.Brush(v.brushes[p.color]);
        was = p;
    }
}

bool Seen(const View& v) {
    auto root = v.host ? v.host.XamlRoot() : nullptr;
    return root && root.IsHostVisible();
}

void Redraw() {  // a new style or new colours show even while nothing plays
    Guard(L"visualizer", [] {
        Draw(g.bar);
        Draw(g.floating);
    });
}

void Tick() {
    const auto heard = ot::viz::Read();
    bool moving = false;
    for (size_t i = 0; i < heard.size(); ++i) {
        float& bar = g.shown[i];
        bar = heard[i] > bar ? bar + (heard[i] - bar) * 0.55f : (std::max)(heard[i], bar - 0.03f);  // up fast, down slowly
        g.peaks[i] = (std::max)(bar, g.peaks[i] - 0.008f);
        moving = moving || g.peaks[i] > 0.004f;
    }
    if (moving) g.turn = std::fmod(g.turn + 0.0012f, 1.0f);
    const bool bar = Seen(g.bar), floating = Seen(g.floating);
    if (bar) Draw(g.bar);
    if (floating) Draw(g.floating);
    g.timer.Interval(std::chrono::milliseconds(moving && (bar || floating) ? 16 : 250));  // idle while paused or minimized
}

void Run() {  // listens and draws only while something shows it
    const bool want = g.bar.host || g.floating.host;
    if (!want) {
        if (g.timer) g.timer.Stop();
        ot::viz::Stop();
        g.shown = g.peaks = {};
        return;
    }
    if (!g.timer) {
        g.timer = mud::DispatcherQueue::GetForCurrentThread().CreateTimer();
        g.timer.Tick([](auto&&, auto&&) { Guard(L"visualizer", Tick); });
    }
    g.timer.Interval(std::chrono::milliseconds(16));
    g.timer.Start();
    ot::viz::Start();
}

void Fill(View& v, const mux::FrameworkElement& host, float opacity) {
    v.host = host;
    v.shapes = mux::Hosting::ElementCompositionPreview::GetElementVisual(host).Compositor().CreateContainerVisual();
    v.shapes.Opacity(opacity);
    mux::Hosting::ElementCompositionPreview::SetElementChildVisual(host, v.shapes);
    host.SizeChanged([](auto&&, auto&&) { Redraw(); });
}

void CloseBar() {
    Guard(L"visualizer", [] {
        uint32_t index = 0;
        if (g.transport && g.bar.host && g.transport.Children().IndexOf(g.bar.host, index)) g.transport.Children().RemoveAt(index);
    });
    g.bar = {};
    g.transport = nullptr;
}

void OpenBar() {
    if (g.bar.host || !g.anchor) return;
    muxc::Grid bar{nullptr};
    for (mux::DependencyObject at = g.anchor; at && !bar; at = muxm::VisualTreeHelper::GetParent(at))
        if (auto grid = at.try_as<muxc::Grid>(); grid && grid.Name() == L"TransportBar") bar = grid;
    if (!bar) return Write(L"visualizer: no player bar found");
    muxc::Border host;
    host.IsHitTestVisible(false);
    muxc::Grid::SetColumnSpan(host, 16);
    muxc::Grid::SetRowSpan(host, 16);
    bar.Children().InsertAt(0, host);  // first: behind the controls
    g.transport = bar;
    g.bar = {};
    g.bar.padX = 14;  // clear of the rounded ends
    Fill(g.bar, host, 0.4f);
}

// ---------------------------------------------------------------- the window

void SavePlace() {
    if (g.place.Width > 0)
        ot::core::SetIniValue(L"visualizer-place", std::to_wstring(g.place.X) + L"," + std::to_wstring(g.place.Y) + L"," +
                                                       std::to_wstring(g.place.Width) + L"," + std::to_wstring(g.place.Height));
}

void CloseFloating() {
    if (!g.window) return;
    auto window = g.window;
    g.window = nullptr;
    g.floating = {};
    SavePlace();
    Guard(L"closing the visualizer window", [&] { window.Close(); });
}

void OpenFloating() {
    if (g.window) return;
    muxc::Grid root;
    root.Name(L"OvertoneVisualizerWindow");
    root.Background(g.background ? g.background : muxm::SolidColorBrush(Color{0, 0, 0, 0}));
    muxc::Border host;
    host.IsHitTestVisible(false);
    root.Children().Append(host);
    mux::Window window;
    window.Content(root);
    window.SystemBackdrop(muxm::DesktopAcrylicBackdrop());
    window.ExtendsContentIntoTitleBar(true);
    window.SetTitleBar(root);  // the whole window is a handle to drag it anywhere
    auto app = window.AppWindow();
    app.Title(L"Overtone visualizer");  // ui.cpp knows it by this name
    app.IsShownInSwitchers(false);
    auto presenter = muw::OverlappedPresenter::Create();
    presenter.IsAlwaysOnTop(true);
    presenter.IsResizable(true);
    presenter.IsMaximizable(false);
    presenter.IsMinimizable(false);
    presenter.SetBorderAndTitleBar(true, false);
    app.SetPresenter(presenter);
    // where it was last time, if that is still on a screen
    winrt::Windows::Graphics::RectInt32 at{};
    const bool saved = swscanf_s(ot::core::IniValue(L"visualizer-place", L"").c_str(), L"%d,%d,%d,%d", &at.X, &at.Y, &at.Width, &at.Height) == 4;
    const auto area = saved ? muw::DisplayArea::GetFromRect(at, muw::DisplayAreaFallback::Primary)
                            : muw::DisplayArea::GetFromWindowId(app.Id(), muw::DisplayAreaFallback::Primary);
    const auto work = area.WorkArea();
    if (!saved) at = {work.X + work.Width - 520, work.Y + work.Height - 300, 480, 240};
    at.Width = std::clamp(at.Width, 160, (std::max)(160, work.Width));
    at.Height = std::clamp(at.Height, 90, (std::max)(90, work.Height));
    at.X = std::clamp(at.X, work.X, work.X + work.Width - at.Width);
    at.Y = std::clamp(at.Y, work.Y, work.Y + work.Height - at.Height);
    app.MoveAndResize(at);
    g.place = at;
    app.Changed([](muw::AppWindow const& moved, muw::AppWindowChangedEventArgs const& e) {
        Guard(L"visualizer window", [&] {
            if (g.window && (e.DidPositionChange() || e.DidSizeChange()))
                g.place = {moved.Position().X, moved.Position().Y, moved.Size().Width, moved.Size().Height};
        });
    });
    // Closed by Alt+F4 or by Apple Music exiting: forget the window only; the saved setting stays.
    window.Closed([](auto&&, auto&&) {
        if (!g.window) return;
        g.window = nullptr;
        g.floating = {};
        Write(L"visualizer window closed");
        SavePlace();
        Guard(L"visualizer", Run);
    });
    g.floating = {};
    g.floating.padX = 16;
    g.floating.padY = 14;
    g.floating.least = 2;  // a thin line in silence, so the window never looks broken
    Fill(g.floating, host, 1.0f);
    g.window = window;
    app.Show(false);  // without taking the focus
    Write(L"visualizer window shown at %d,%d, %dx%d", at.X, at.Y, at.Width, at.Height);
}

// ---------------------------------------------------------------- album colours

// Two colours from the cover: the average of its livelier pixels in the upper and in the lower half, brightened.
winrt::fire_and_forget ReadAlbum() {
    try {
        auto root = g.anchor ? g.anchor.XamlRoot() : nullptr;
        auto lcd = root ? ot::ui::FindNamed(root.Content(), L"LCD") : nullptr;
        auto cover = lcd ? ot::ui::FindNamed(lcd, L"StaticArtwork").try_as<muxc::Image>() : nullptr;
        if (!cover || cover.ActualWidth() <= 0) co_return;
        muxm::Imaging::RenderTargetBitmap bitmap;
        co_await bitmap.RenderAsync(cover, 16, 16);
        auto pixels = co_await bitmap.GetPixelsAsync();  // BGRA
        const uint8_t* p = pixels.data();
        const uint32_t count = pixels.Length() / 4;
        std::vector<Rgb> found;
        for (uint32_t half = 0; half < 2; ++half) {
            float r = 0, gr = 0, b = 0, sum = 0;
            for (uint32_t i = half * count / 2; i < (half + 1) * count / 2; ++i) {
                const float x[] = {p[4 * i + 2] / 255.0f, p[4 * i + 1] / 255.0f, p[4 * i] / 255.0f};
                const float weight = 0.02f + *std::max_element(x, x + 3) - *std::min_element(x, x + 3);
                r += x[0] * weight, gr += x[1] * weight, b += x[2] * weight, sum += weight;
            }
            const float top = (std::max)({r, gr, b});
            if (sum <= 0 || top <= 0) co_return;
            found.push_back({0.1f + 0.9f * r / top, 0.1f + 0.9f * gr / top, 0.1f + 0.9f * b / top});
        }
        g.album = found;
        Write(L"visualizer: colours read from the cover");
        Redraw();
    } catch (...) {
    }
}

void QueueAlbum() {
    if (g.colors != L"album" || (!g.bar.host && !g.floating.host)) return;
    if (!g.albumTimer) {  // Apple loads the new cover a moment after the song changes
        g.albumTimer = Once(1200, [] { ReadAlbum(); });
    }
    g.albumTimer.Stop();
    g.albumTimer.Start();
}

template <size_t N>
bool Known(const ot::vizlook::Named (&list)[N], const std::wstring& tag) {
    return std::any_of(std::begin(list), std::end(list), [&](auto const& x) { return tag == x.tag; });
}

}  // namespace

namespace ot::vizview {

void Attach(const mux::FrameworkElement& inBar) {
    g.anchor = inBar;
    if (const auto tag = ot::core::IniValue(L"visualizer-style", L"bars"); Known(vizlook::kStyles, tag)) g.style = tag;
    if (const auto tag = ot::core::IniValue(L"visualizer-colors", L"theme"); Known(vizlook::kColors, tag)) g.colors = tag;
    if (ot::core::IniValue(L"visualizer", L"0") == L"1") SetBar(true);
    if (ot::core::IniValue(L"visualizer-window", L"0") == L"1") {  // once Apple Music's own window is up
        g.openTimer = Once(5000, [] { ot::vizview::SetFloating(true); });
        g.openTimer.Start();
    }
}

void Detach() {
    if (g.openTimer) g.openTimer.Stop();
    g.openTimer = nullptr;
    if (g.safeTimer && g.safeTimer.IsRunning()) {
        g.safeTimer.Stop();
        ot::core::SetIniValue(L"visualizer-window", L"1");
    }
    CloseBar();
    CloseFloating();
    Guard(L"visualizer", Run);
    if (g.albumTimer) g.albumTimer.Stop();
    g.anchor = nullptr;
}

void MainWindowClosing() {
    CloseFloating();
    Guard(L"visualizer", Run);
}

void SongChanged() { Guard(L"album colours", QueueAlbum); }

void SetTheme(Color accent, const muxm::Brush& background) {
    g.theme = {{accent.R / 255.0f, accent.G / 255.0f, accent.B / 255.0f}};
    g.background = background;
    Guard(L"visualizer", [] {
        if (auto root = g.window ? g.window.Content().try_as<muxc::Grid>() : nullptr)
            root.Background(g.background ? g.background : muxm::SolidColorBrush(Color{0, 0, 0, 0}));
    });
    Redraw();
}

bool Bar() { return g.bar.host != nullptr; }

void SetBar(bool on) {
    Guard(L"visualizer", on ? OpenBar : CloseBar);
    if (on && !g.bar.shapes) CloseBar();  // it failed half-way
    Guard(L"visualizer", Run);
    ot::core::SetIniValue(L"visualizer", on ? L"1" : L"0");
    SongChanged();
    Write(L"visualizer in the player bar %s", Bar() ? L"on" : L"off");
}

bool Floating() { return g.window != nullptr; }

void SetFloating(bool on) {
    // Remembered as on only once it has run for a while, so it can never stop Apple Music from starting.
    ot::core::SetIniValue(L"visualizer-window", L"0");
    if (g.safeTimer) g.safeTimer.Stop();
    Guard(L"visualizer window", on ? OpenFloating : CloseFloating);
    Guard(L"visualizer", Run);
    if (g.window) {
        if (!g.safeTimer) g.safeTimer = Once(10000, [] { if (g.window) ot::core::SetIniValue(L"visualizer-window", L"1"); });
        g.safeTimer.Start();
    }
    SongChanged();
    Write(L"visualizer window %s", Floating() ? L"on" : L"off");
}

std::wstring Style() { return g.style; }

void SetStyle(const std::wstring& tag) {
    if (!Known(vizlook::kStyles, tag)) return;
    g.style = tag;
    ot::core::SetIniValue(L"visualizer-style", tag);
    Redraw();
}

std::wstring Colors() { return g.colors; }

void SetColors(const std::wstring& tag) {
    if (!Known(vizlook::kColors, tag)) return;
    g.colors = tag;
    ot::core::SetIniValue(L"visualizer-colors", tag);
    Redraw();
    SongChanged();
}

}  // namespace ot::vizview
