// Overtone WinUI layer: everything that needs real WinUI objects rather than property handles.
//   - glass / gradient brushes for theme values: acrylic(), linear(), radial()
//   - the window backdrop (@backdrop: acrylic | mica | mica-alt)
//   - the Themes row in Apple Music's sidebar, right under its second item, and the full Themes page
// Runs only on Apple Music's UI threads (called from tap.cpp). Nothing here may throw into XAML.
#include "pch.h"

#include "core.h"
#include "extras.h"
#include "log.h"
#include "player.h"
#include "song.h"
#include "vizlook.h"
#include "vizview.h"

namespace amp = winrt::AMP::Services;
namespace wf = winrt::Windows::Foundation;
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace muxcp = winrt::Microsoft::UI::Xaml::Controls::Primitives;
namespace muxm = winrt::Microsoft::UI::Xaml::Media;
namespace muxs = winrt::Microsoft::UI::Xaml::Shapes;
namespace fs = std::filesystem;
using Color = winrt::Windows::UI::Color;
using ot::log::Write;

#define OT_XMLNS                                                              \
    L"xmlns=\"http://schemas.microsoft.com/winfx/2006/xaml/presentation\" " \
    L"xmlns:x=\"http://schemas.microsoft.com/winfx/2006/xaml\" "
// Theme card size, shared by the card and the placeholder holding its spot until it is built.
#define OT_CARD_W L"228"
#define OT_CARD_H L"236"

namespace ot::ui {
mux::FrameworkElement FindNamed(const mux::DependencyObject& root, const wchar_t* name, int depth) {
    if (!root || depth > 32) return nullptr;
    const int n = muxm::VisualTreeHelper::GetChildrenCount(root);
    for (int i = 0; i < n; ++i) {
        auto child = muxm::VisualTreeHelper::GetChild(root, i);
        if (auto fe = child.try_as<mux::FrameworkElement>(); fe && fe.Name() == name) return fe;
        if (auto hit = FindNamed(child, name, depth + 1)) return hit;
    }
    return nullptr;
}
}  // namespace ot::ui
using ot::ui::FindNamed;

namespace {

// Palette outline: rim, four paint dots and a thumb hole, on a 20x20 grid with even-odd fill so it reads
// as a line icon like Apple Music's own sidebar icons. The row's Foreground colors it.
constexpr wchar_t kPaletteIcon[] =
    L"F0 M10,2.4 C14.3,2.4 17.6,5.4 17.6,9.3 C17.6,11.9 15.6,13.1 13.7,13.1 L12.4,13.1 C11.6,13.1 11.1,13.7 "
    L"11.1,14.4 C11.1,14.8 11.3,15.1 11.5,15.4 C11.8,15.8 12,16.2 12,16.7 C12,17.4 11.3,17.6 10,17.6 "
    L"C5.8,17.6 2.4,14.2 2.4,10 C2.4,5.8 5.8,2.4 10,2.4 Z "
    L"M10,3.7 C6.5,3.7 3.7,6.5 3.7,10 C3.7,13.5 6.5,16.3 10,16.3 C10.3,16.3 10.6,16.3 10.7,16.2 "
    L"C10.6,16.1 10.5,15.9 10.4,15.8 C10.1,15.4 9.8,14.9 9.8,14.4 C9.8,12.9 11,11.8 12.4,11.8 L13.7,11.8 "
    L"C15,11.8 16.3,11 16.3,9.3 C16.3,6.2 13.6,3.7 10,3.7 Z "
    L"M5.25,10.2 A1.15,1.15 0 1 1 7.55,10.2 A1.15,1.15 0 1 1 5.25,10.2 Z "
    L"M6.85,6.9 A1.15,1.15 0 1 1 9.15,6.9 A1.15,1.15 0 1 1 6.85,6.9 Z "
    L"M10.75,6.6 A1.15,1.15 0 1 1 13.05,6.6 A1.15,1.15 0 1 1 10.75,6.6 Z "
    L"M13.05,9.0 A1.15,1.15 0 1 1 15.35,9.0 A1.15,1.15 0 1 1 13.05,9.0 Z";

constexpr wchar_t kGlassDesktop[] = L"linear(135, #FF3B6FB6, #FF8E5BB5, #FFE79A6B)";

struct XamlSource {
    InstanceHandle handle = 0;
    mux::Hosting::DesktopWindowXamlSource src{nullptr};
    HWND window = nullptr;  // its top-level window, read while alive: a closed source must never be touched again
    muxm::SystemBackdrop original{nullptr};
    bool saved = false;
    std::wstring applied;  // "" = Apple Music's own backdrop
};

struct UiState {
    muxc::NavigationView nav{nullptr};
    InstanceHandle navHandle = 0;

    // Sidebar row. Apple's list is bound to Apple's own data, so nothing is inserted into it: the repeater
    // is wrapped in a Grid together with our row, and a bottom margin on Apple's second row opens the gap.
    muxc::ScrollViewer menuScroller{nullptr};
    muxc::ItemsRepeater menuRepeater{nullptr};
    muxc::Grid menuHost{nullptr};
    muxc::Grid row{nullptr}, rowPlate{nullptr};
    muxs::Rectangle rowIndicator{nullptr};
    muxc::Viewbox rowIconBox{nullptr};
    muxc::PathIcon rowIcon{nullptr};
    muxc::TextBlock rowLabel{nullptr};
    mux::FrameworkElement gapItem{nullptr};
    mux::Thickness gapOriginal{};
    wf::IInspectable gapLocal{nullptr};  // Apple's local Margin on gapItem, or UnsetValue
    winrt::event_token repeaterSizeToken{};
    bool hover = false, pressed = false, indicatorStyled = false;

    // Themes page, layered over Apple's page frame while open.
    muxc::Frame frame{nullptr};
    muxc::Panel pageHost{nullptr};
    muxc::Grid page{nullptr};
    wf::IInspectable frameLocal{nullptr}, indicatorLocal{nullptr};  // local Visibility values to put back
    mux::FrameworkElement hiddenIndicator{nullptr};
    muxc::Control unhighlighted{nullptr};                     // Apple's selected row, shown unselected while our page is open
    muxc::NavigationViewItem unhighlightedItem{nullptr};
    winrt::event_token navigatedToken{}, invokedToken{}, selectionToken{};
    wf::IInspectable navTapped{nullptr};  // our Tapped handler on the sidebar, to remove it again
    int64_t frameVisibilityToken = 0;
    bool pageOpen = false, syncing = false;
    winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer pageTimer{nullptr};  // frees the closed page
    // Theme cards are built as they scroll into view and kept between visits.
    struct CardSlot {
        std::wstring name;
        fs::path path;
        muxc::Grid holder{nullptr};
        muxc::Button card{nullptr};
        muxm::Brush accent{nullptr};
        winrt::event_token token{};
    };
    std::vector<CardSlot> slots;
    std::wstring cardsSignature;  // theme files and their write times when the slots were laid out
    muxc::Button originalCard{nullptr};

    // artwork(): brushes showing the current song's cover, refreshed when the song changes.
    std::vector<muxm::ImageBrush> artBrushes;
    std::vector<muxm::AcrylicBrush> artTints;  // acrylic(artwork, ...): glass tinted by the cover's colour
    int sampleCountdown = 0;                   // ticks left to re-sample the tint after a song change
    winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer artTimer{nullptr};
    std::wstring artUri;
    // Preview mode: fake the sidebar playlist names for screenshots, with the real ones kept to restore.
    winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer previewTimer{nullptr};
    std::vector<std::pair<muxc::TextBlock, winrt::hstring>> previewNames;

    std::vector<XamlSource> sources;
};

// Per-thread state, intentionally never freed: XAML objects must not be released during process teardown.
std::mutex g_statesLock;
std::unordered_map<DWORD, UiState*> g_states;

UiState& State() {
    std::lock_guard g(g_statesLock);
    UiState*& s = g_states[GetCurrentThreadId()];
    if (!s) s = new UiState();
    return *s;
}

// ---------------------------------------------------------------- handles <-> objects

wf::IInspectable FromHandle(InstanceHandle h) {
    ::IInspectable* raw = nullptr;
    if (FAILED(ot::core::Diag()->GetIInspectableFromHandle(h, &raw)) || !raw) return nullptr;
    wf::IInspectable obj{nullptr};
    winrt::attach_abi(obj, raw);
    return obj;
}

InstanceHandle Register(const wf::IInspectable& obj) {
    InstanceHandle h = 0;
    ot::core::Diag()->RegisterInstance(static_cast<::IInspectable*>(winrt::get_abi(obj)), &h);
    return h;
}

// ---------------------------------------------------------------- small helpers

std::wstring Trim(std::wstring_view s) {
    size_t b = 0, e = s.size();
    while (b < e && std::iswspace(s[b])) ++b;
    while (e > b && std::iswspace(s[e - 1])) --e;
    return std::wstring(s.substr(b, e - b));
}

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

std::vector<std::wstring> SplitArgs(std::wstring_view s) {
    std::vector<std::wstring> out;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); ++i)
        if (i == s.size() || s[i] == L',') {
            out.push_back(Trim(s.substr(start, i - start)));
            start = i + 1;
        }
    return out;
}

}  // namespace

// Shared with player.cpp (declared in player.h).
bool ot::ui::ParseColor(const std::wstring& raw, Color& c) {
    std::wstring s = Lower(Trim(raw));
    if (s == L"transparent") { c = {0, 255, 255, 255}; return true; }
    if (s.size() < 2 || s[0] != L'#') return false;
    unsigned long v = wcstoul(s.c_str() + 1, nullptr, 16);
    if (s.size() == 7) { c = {255, BYTE(v >> 16), BYTE(v >> 8), BYTE(v)}; return true; }
    if (s.size() == 9) { c = {BYTE(v >> 24), BYTE(v >> 16), BYTE(v >> 8), BYTE(v)}; return true; }
    return false;
}
using ot::ui::ParseColor;

namespace {

double Num(const std::wstring& s, double fallback) {
    if (s.empty()) return fallback;
    wchar_t* end = nullptr;
    double v = wcstod(s.c_str(), &end);
    return end == s.c_str() ? fallback : v;
}

std::wstring XmlEscape(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) {
        switch (c) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        default: out += c;
        }
    }
    if (!out.empty() && out[0] == L'{') out.insert(0, L"{}");  // XAML reads a leading '{' as a markup extension
    return out;
}

template <typename T>
T Load(const std::wstring& xaml) {
    return mux::Markup::XamlReader::Load(xaml).as<T>();
}

template <typename T>
T Named(const mux::FrameworkElement& root, const wchar_t* name) {
    auto o = root.FindName(name);
    return o ? o.try_as<T>() : T{nullptr};
}

muxc::TextBlock FindLabel(const mux::DependencyObject& root, int depth = 0) {
    if (!root || depth > 32) return nullptr;
    const int n = muxm::VisualTreeHelper::GetChildrenCount(root);
    for (int i = 0; i < n; ++i) {
        auto child = muxm::VisualTreeHelper::GetChild(root, i);
        if (auto t = child.try_as<muxc::TextBlock>(); t && !t.Text().empty()) return t;
        if (auto hit = FindLabel(child, depth + 1)) return hit;
    }
    return nullptr;
}

// The biggest visible TextBlock named `name` under root (used to copy Apple's page title style).
muxc::TextBlock FindLargestNamed(const mux::DependencyObject& root, const wchar_t* name, int depth = 0) {
    if (!root || depth > 40) return nullptr;
    muxc::TextBlock best{nullptr};
    const int n = muxm::VisualTreeHelper::GetChildrenCount(root);
    for (int i = 0; i < n; ++i) {
        auto child = muxm::VisualTreeHelper::GetChild(root, i);
        if (auto t = child.try_as<muxc::TextBlock>(); t && t.Name() == name && t.ActualWidth() > 0)
            if (!best || t.FontSize() > best.FontSize()) best = t;
        if (auto hit = FindLargestNamed(child, name, depth + 1))
            if (!best || hit.FontSize() > best.FontSize()) best = hit;
    }
    return best;
}

wf::Point Rel(const mux::UIElement& e, const mux::UIElement& to) {
    return e.TransformToVisual(to).TransformPoint({0, 0});
}

bool Same(const mux::Thickness& a, const mux::Thickness& b) {
    return std::abs(a.Left - b.Left) < 0.5 && std::abs(a.Top - b.Top) < 0.5 && std::abs(a.Right - b.Right) < 0.5 &&
           std::abs(a.Bottom - b.Bottom) < 0.5;
}

std::wstring BrushText(const muxm::Brush& b) {
    if (auto s = b.try_as<muxm::SolidColorBrush>()) {
        auto c = s.Color();
        wchar_t buf[32];
        swprintf_s(buf, L"#%02X%02X%02X%02X", c.A, c.R, c.G, c.B);
        std::wstring out = buf;
        if (s.Opacity() < 1.0) { swprintf_s(buf, L"*%.2f", s.Opacity()); out += buf; }
        return out;
    }
    std::wstring name(winrt::get_class_name(b));
    return name.substr(name.rfind(L'.') + 1);
}

// ---------------------------------------------------------------- brushes from theme values

// mesh(#base, ..., #light x y width height, ...): several soft lights over a base that runs from top to bottom.
// Places and sizes are percent of the area. Painted once into a small picture that the GPU stretches smoothly.
muxm::Brush MeshBrush(const std::vector<std::wstring>& args) {
    struct Light { Color c; float x, y, w, h; };
    std::vector<Color> base;
    std::vector<Light> lights;
    for (auto const& arg : args) {
        std::wistringstream in(arg);
        std::wstring name;
        Light l{{}, 50, 50, 50, 0};
        in >> name;
        if (!ParseColor(name, l.c)) return nullptr;
        if (!(in >> l.x)) { base.push_back(l.c); continue; }
        if (!(in >> l.y >> l.w) || l.w <= 0) return nullptr;
        if (!(in >> l.h) || l.h <= 0) l.h = l.w;
        lights.push_back(l);
    }
    if (base.empty()) return nullptr;
    constexpr int kWidth = 240, kHeight = 150;
    muxm::Imaging::WriteableBitmap picture(kWidth, kHeight);
    uint8_t* out = picture.PixelBuffer().data();
    uint32_t noise = 1;
    for (int y = 0; y < kHeight; ++y)
        for (int x = 0; x < kWidth; ++x, out += 4) {
            const float px = 100.0f * x / (kWidth - 1), py = 100.0f * y / (kHeight - 1);
            const float at = py / 100 * float(base.size() - 1);
            const size_t i = (std::min)(size_t(at), base.size() - 1), next = (std::min)(i + 1, base.size() - 1);
            const float t = at - float(i);
            float r = base[i].R + (base[next].R - base[i].R) * t, g = base[i].G + (base[next].G - base[i].G) * t,
                  b = base[i].B + (base[next].B - base[i].B) * t;
            for (auto const& l : lights) {
                const float dx = (px - l.x) / l.w, dy = (py - l.y) / l.h, reach = dx * dx + dy * dy;
                if (reach >= 1) continue;
                const float a = (1 - reach) * (1 - reach) * l.c.A / 255;
                r += (l.c.R - r) * a, g += (l.c.G - g) * a, b += (l.c.B - b) * a;
            }
            noise = noise * 1664525 + 1013904223;
            const float grain = float(noise >> 24) / 256;  // rounds up or down at random, so dark blends show no bands
            out[0] = BYTE((std::min)(b + grain, 255.0f)), out[1] = BYTE((std::min)(g + grain, 255.0f));
            out[2] = BYTE((std::min)(r + grain, 255.0f)), out[3] = 255;
        }
    picture.Invalidate();
    muxm::ImageBrush brush;
    brush.ImageSource(picture);
    brush.Stretch(muxm::Stretch::Fill);
    return brush;
}

muxm::Brush BrushFrom(const std::wstring& raw) {
    const std::wstring expr = Trim(raw);
    Color c{};
    if (ParseColor(expr, c)) return muxm::SolidColorBrush(c);
    const size_t open = expr.find(L'('), close = expr.rfind(L')');
    if (open == std::wstring::npos || close == std::wstring::npos || close < open) return nullptr;
    const std::wstring fn = Lower(Trim(std::wstring_view(expr).substr(0, open)));
    const auto args = SplitArgs(std::wstring_view(expr).substr(open + 1, close - open - 1));

    if (fn == L"mesh") return MeshBrush(args);
    if (fn == L"acrylic") {  // acrylic(tint, tintOpacity, luminosityOpacity, fallback)
        if (args.empty() || !ParseColor(args[0], c)) return nullptr;
        muxm::AcrylicBrush b;
        b.TintColor(c);
        b.TintOpacity(Num(args.size() > 1 ? args[1] : L"", 0.5));
        if (args.size() > 2) b.TintLuminosityOpacity(winrt::box_value(Num(args[2], 0.5)).as<wf::IReference<double>>());
        Color fallback = c;
        if (args.size() > 3) ParseColor(args[3], fallback);
        b.FallbackColor(fallback);
        return b;
    }
    if (fn == L"linear" || fn == L"radial") {  // linear(angle, c1, c2, ...)  radial(c1, c2, ...)
        const size_t first = fn == L"linear" ? 1 : 0;
        if (args.size() < first + 2) return nullptr;
        std::vector<muxm::GradientStop> stops;
        const size_t n = args.size() - first;
        for (size_t i = 0; i < n; ++i) {
            if (!ParseColor(args[first + i], c)) return nullptr;
            muxm::GradientStop stop;
            stop.Color(c);
            stop.Offset(n == 1 ? 0.0 : double(i) / double(n - 1));
            stops.push_back(stop);
        }
        if (fn == L"linear") {
            const double rad = Num(args[0], 180.0) * 3.14159265358979 / 180.0;  // CSS angles: 0 = up, 90 = right
            const double sx = std::sin(rad) * 0.5, cy = std::cos(rad) * 0.5;
            muxm::LinearGradientBrush b;
            for (auto& s : stops) b.GradientStops().Append(s);
            b.StartPoint({float(0.5 - sx), float(0.5 + cy)});
            b.EndPoint({float(0.5 + sx), float(0.5 - cy)});
            return b;
        }
        muxm::RadialGradientBrush b;
        for (auto& s : stops) b.GradientStops().Append(s);
        return b;
    }
    return nullptr;
}

// ---------------------------------------------------------------- backdrop

// See-through window material: thin desktop acrylic with our own tint and luminosity. Windows' stock
// DesktopAcrylicBackdrop is ~96% opaque in dark mode; this is what makes glass themes actually clear.
namespace msb = winrt::Microsoft::UI::Composition::SystemBackdrops;
struct GlassBackdrop : muxm::SystemBackdropT<GlassBackdrop> {
    GlassBackdrop(Color tint, float tintOpacity, float luminosity) : m_tint(tint), m_tintOpacity(tintOpacity), m_luminosity(luminosity) {}

    void OnTargetConnected(winrt::Microsoft::UI::Composition::ICompositionSupportsSystemBackdrop const& target, mux::XamlRoot const& root) {
        muxm::SystemBackdropT<GlassBackdrop>::OnTargetConnected(target, root);
        m_controller = msb::DesktopAcrylicController();
        m_controller.Kind(msb::DesktopAcrylicKind::Thin);
        m_controller.TintColor(m_tint);
        m_controller.TintOpacity(m_tintOpacity);
        m_controller.LuminosityOpacity(m_luminosity);
        m_controller.FallbackColor(m_tint);
        // The default configuration follows window focus and turns acrylic into a solid color whenever Apple
        // Music is not the active window; glass themes should stay see-through.
        msb::SystemBackdropConfiguration config;
        config.IsInputActive(true);
        config.Theme(msb::SystemBackdropTheme::Dark);
        m_config = config;
        m_controller.SetSystemBackdropConfiguration(config);
        m_controller.AddSystemBackdropTarget(target);
    }

    void OnTargetDisconnected(winrt::Microsoft::UI::Composition::ICompositionSupportsSystemBackdrop const& target) {
        muxm::SystemBackdropT<GlassBackdrop>::OnTargetDisconnected(target);
        if (!m_controller) return;
        m_controller.RemoveSystemBackdropTarget(target);
        m_controller.Close();
        m_controller = nullptr;
    }

    Color m_tint;
    float m_tintOpacity, m_luminosity;
    msb::DesktopAcrylicController m_controller{nullptr};
    msb::SystemBackdropConfiguration m_config{nullptr};  // the controller only keeps a weak reference
};

// "clear": no window material at all, so the desktop shows between the panes. The backdrop slot gets a
// transparent system brush, and DWM blur-behind with an off-window region gives the window per-pixel alpha
// (without it the transparent pixels render black).
// WinUI's window fills its whole client area on WM_ERASEBKGND with an opaque theme colour, and the XAML island
// sits 1px below the top edge, so that strip shows as a white line once the window is see-through.
// GDI black is fully transparent under blur-behind.
// Paints the client rows above the XAML island transparent black, straight into the window's surface.
// Returns the pixel colour found there first (for the log).
COLORREF ClearTopStrip(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    rc.bottom = std::min<LONG>(rc.bottom, 2);
    HDC dc = GetDC(h);
    if (!dc) return CLR_INVALID;
    const COLORREF before = GetPixel(dc, rc.right / 2, 0);
    FillRect(dc, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    ReleaseDC(h, dc);
    return before;
}

LRESULT CALLBACK ClearEraseProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    if (m == WM_ERASEBKGND) {
        static bool logged = false;
        if (!logged) logged = true, Write(L"see-through: took over a window erase");
        RECT rc;
        GetClientRect(h, &rc);
        FillRect(reinterpret_cast<HDC>(w), &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        return 1;
    }
    if (m == WM_NCDESTROY) RemoveWindowSubclass(h, ClearEraseProc, id);
    const LRESULT r = DefSubclassProc(h, m, w, l);
    if (m == WM_PAINT || m == WM_SIZE || m == WM_ACTIVATE) ClearTopStrip(h);  // whatever WinUI painted there
    if (m == WM_ACTIVATE || m == WM_SIZE || m == WM_WINDOWPOSCHANGED || m == WM_DWMCOMPOSITIONCHANGED) {
        // Apple Music's window code extends the caption 1px into the client area for its custom title bar,
        // and Windows paints caption material there: the line along the top. Keep it un-extended.
        const MARGINS none{0, 0, 0, 0};
        DwmExtendFrameIntoClientArea(h, &none);
    }
    return r;
}

void SetSeeThrough(HWND hwnd, bool on) {
    if (!IsWindow(hwnd)) return;
    const BOOL sub = on ? SetWindowSubclass(hwnd, ClearEraseProc, 1, 0) : RemoveWindowSubclass(hwnd, ClearEraseProc, 1);
    HRGN rgn = on ? CreateRectRgn(-2, -2, -1, -1) : nullptr;
    DWM_BLURBEHIND bb{DWM_BB_ENABLE | (on ? DWM_BB_BLURREGION : 0u), on, rgn, FALSE};
    const HRESULT blur = DwmEnableBlurBehindWindow(hwnd, &bb);
    if (rgn) DeleteObject(rgn);
    const COLORREF border = on ? DWMWA_COLOR_NONE : DWMWA_COLOR_DEFAULT;  // drop the square 1px outline
    const HRESULT edge = DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof border);
    const MARGINS none{0, 0, 0, 0};  // see ClearEraseProc; off: a frame change below lets Apple's code re-extend it
    const HRESULT extend = on ? DwmExtendFrameIntoClientArea(hwnd, &none) : S_OK;
    // Windows still draws a 1px caption strip behind the top row of the client area, in the caption colour
    // (white in light mode); with nothing in front of it that shows as a line. Make it as dark as Windows allows.
    // Windows draws the window's top border inside the client area (y=0) for these windows, and hiding the
    // border colour does not reach that segment; in dark frame mode it is drawn dark instead of white.
    static BOOL appDark = FALSE;  // Apple Music's own setting, put back on detach
    if (on) DwmGetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &appDark, sizeof appDark);
    const BOOL dark = on ? TRUE : appDark;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    const COLORREF caption = on ? RGB(0, 0, 0) : DWMWA_COLOR_DEFAULT;
    const HRESULT frame = DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof caption);
    if (!on)  // lets Apple Music's window code put its own frame extension back
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME);
    if (on) ClearTopStrip(hwnd);
    wchar_t cls[64] = L"";
    GetClassNameW(hwnd, cls, 64);
    Write(L"see-through %s: window %p (%s, top-level %d) subclass %d, blur 0x%08X, border 0x%08X, caption 0x%08X, extend 0x%08X",
          on ? L"on" : L"off", hwnd, cls, int(GetAncestor(hwnd, GA_ROOT) == hwnd), sub, static_cast<unsigned>(blur),
          static_cast<unsigned>(edge), static_cast<unsigned>(frame), static_cast<unsigned>(extend));
}

struct ClearBackdrop : muxm::SystemBackdropT<ClearBackdrop> {
    void OnTargetConnected(winrt::Microsoft::UI::Composition::ICompositionSupportsSystemBackdrop const& target, mux::XamlRoot const& root) {
        muxm::SystemBackdropT<ClearBackdrop>::OnTargetConnected(target, root);
        try {
            Connect(target, root);
        } catch (...) {
            Write(L"see-through backdrop could not start");
        }
    }

    void Connect(winrt::Microsoft::UI::Composition::ICompositionSupportsSystemBackdrop const& target, mux::XamlRoot const& root) {
        // System composition needs a Windows.System dispatcher queue on this thread. Kept for the process and
        // never released: a thread_local would be destroyed as Apple Music's UI thread exits.
        static thread_local ABI::Windows::System::IDispatcherQueueController* queue = nullptr;
        if (!winrt::Windows::System::DispatcherQueue::GetForCurrentThread() && !queue) {
            DispatcherQueueOptions o{sizeof o, DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE};
            winrt::check_hresult(CreateDispatcherQueueController(o, &queue));
        }
        if (!m_compositor) m_compositor = winrt::Windows::UI::Composition::Compositor();
        target.SystemBackdrop(m_compositor.CreateColorBrush(Color{0, 0, 0, 0}));
        auto environment = root ? root.ContentIslandEnvironment() : nullptr;  // null objects crash, they don't throw
        if (!environment) return;
        m_hwnd = reinterpret_cast<HWND>(environment.AppWindowId().Value);
        SetSeeThrough(m_hwnd, true);
    }

    void OnTargetDisconnected(winrt::Microsoft::UI::Composition::ICompositionSupportsSystemBackdrop const& target) {
        muxm::SystemBackdropT<ClearBackdrop>::OnTargetDisconnected(target);
        target.SystemBackdrop(nullptr);
        SetSeeThrough(m_hwnd, false);
    }

    winrt::Windows::UI::Composition::Compositor m_compositor{nullptr};
    HWND m_hwnd = nullptr;
};

// "acrylic(#tint, tintOpacity, luminosityOpacity)" -> GlassBackdrop; null otherwise.
muxm::SystemBackdrop MakeGlass(const std::wstring& spec) {
    const size_t open = spec.find(L'('), close = spec.rfind(L')');
    if (spec.rfind(L"acrylic(", 0) != 0 || close == std::wstring::npos) return nullptr;
    const auto args = SplitArgs(std::wstring_view(spec).substr(open + 1, close - open - 1));
    Color tint{255, 16, 16, 24};
    if (!args.empty()) ParseColor(args[0], tint);
    return winrt::make<GlassBackdrop>(tint, float(Num(args.size() > 1 ? args[1] : L"", 0.0)),
                                      float(Num(args.size() > 2 ? args[2] : L"", 0.15)));
}

// The floating lyrics window (extras.cpp), told apart by its window title.
bool IsOwnWindow(HWND window) {
    wchar_t title[32] = L"";
    GetWindowTextW(window, title, 32);
    return wcscmp(title, L"Overtone lyrics") == 0 || wcscmp(title, L"Overtone visualizer") == 0;
}

void ApplyBackdrop(UiState& s, const std::wstring& want) {
    // Touching the XAML host of a window that has closed (the equalizer, the lyrics window) crashes Apple Music
    // outright, with no error to catch: drop closed windows before anything else.
    s.sources.erase(std::remove_if(s.sources.begin(), s.sources.end(), [](auto& x) { return !x.window || !IsWindow(x.window); }),
                    s.sources.end());
    for (auto& x : s.sources) {
        try {
            if (x.applied == want) continue;
            if (IsOwnWindow(x.window)) continue;  // Overtone's own floating windows keep their own backdrop
            if (!x.saved) {
                x.original = x.src.SystemBackdrop();
                x.saved = true;
            }
            muxm::SystemBackdrop b = x.original;
            if (auto glass = MakeGlass(want)) b = glass;
            else if (want == L"clear") b = winrt::make<ClearBackdrop>();
            else if (want == L"acrylic") b = muxm::DesktopAcrylicBackdrop();
            else if (want == L"mica") b = muxm::MicaBackdrop();
            else if (want == L"mica-alt") {
                muxm::MicaBackdrop m;
                m.Kind(winrt::Microsoft::UI::Composition::SystemBackdrops::MicaKind::BaseAlt);
                b = m;
            }
            x.src.SystemBackdrop(b);
            x.applied = (b == x.original) ? L"" : want;
            Write(L"backdrop -> %s", x.applied.empty() ? L"Apple Music's own" : x.applied.c_str());
        } catch (winrt::hresult_error const& e) {
            Write(L"backdrop '%s' failed: 0x%08X %s", want.c_str(), static_cast<unsigned>(e.code()), e.message().c_str());
        }
    }
}

// Puts a property back exactly as Apple had it: its own local value, or none so its style applies again.
void RestoreLocal(mux::DependencyObject const& o, mux::DependencyProperty const& p, wf::IInspectable const& local) {
    if (!local || local == mux::DependencyProperty::UnsetValue()) o.ClearValue(p);
    else o.SetValue(p, local);
}

// ---------------------------------------------------------------- Themes page

void HidePage(UiState& s);
void EjectPage(UiState& s);

// The Equalizer tab: a mixing-desk panel, one fader for the preamp and one per band, with the curve behind them.
constexpr double kEqHeight = 220, kEqKnob = 14;  // the faders' height and their knob's
constexpr uint32_t kEqFixedItems = 7;            // the ComboBoxItems below; the user's own presets follow them

double EqY(double db) {  // where a level sits: the middle of a knob at that level
    return kEqKnob / 2 + (ot::extras::kEqMax - db) / (2 * ot::extras::kEqMax) * (kEqHeight - kEqKnob);
}

std::wstring EqXaml() {
    static const wchar_t* const kBands[] = {L"Preamp", L"32", L"64", L"125", L"250", L"500", L"1K", L"2K", L"4K", L"8K", L"16K"};
    std::wstring x =
        L"<Grid x:Name=\"OvertoneEqTab\" Visibility=\"Collapsed\"><Grid.ColumnDefinitions><ColumnDefinition Width=\"*\" MaxWidth=\"760\"/></Grid.ColumnDefinitions>"
        L"<StackPanel Spacing=\"14\">"
        L"<TextBlock FontSize=\"14\" Opacity=\"0.65\" TextWrapping=\"Wrap\" Text=\"Drag a band to shape the sound, or use the arrow keys. "
        L"Double-click a band to set it back to 0.\"/>"
        L"<Grid ColumnSpacing=\"10\"><Grid.ColumnDefinitions><ColumnDefinition Width=\"*\" MaxWidth=\"260\"/><ColumnDefinition Width=\"Auto\"/>"
        L"<ColumnDefinition Width=\"Auto\"/><ColumnDefinition Width=\"Auto\"/></Grid.ColumnDefinitions>"
        L"<ComboBox x:Name=\"OvertoneEq\" AutomationProperties.Name=\"Equalizer preset\" HorizontalAlignment=\"Stretch\">"
        L"<ComboBoxItem Content=\"Off\" Tag=\"off\"/>"
        L"<ComboBoxItem Content=\"Match the song's genre\" Tag=\"genre\"/>"
        L"<ComboBoxItem Content=\"Custom\" Tag=\"custom\"/>"
        L"<ComboBoxItem Content=\"Super Bass\" Tag=\"superbass\"/>"
        L"<ComboBoxItem Content=\"V-Shape\" Tag=\"vshape\"/>"
        L"<ComboBoxItem Content=\"Warm\" Tag=\"warm\"/>"
        L"<ComboBoxItem Content=\"Vocal Boost\" Tag=\"vocal\"/></ComboBox>"
        L"<ToggleButton x:Name=\"OvertoneEqBypass\" Grid.Column=\"1\" Content=\"Bypass\" CornerRadius=\"8\" "
        L"ToolTipService.ToolTip=\"Hear the song without the equalizer, to compare\"/>"
        L"<Button x:Name=\"OvertoneEqAuto\" Grid.Column=\"2\" Content=\"Auto preamp\" CornerRadius=\"8\" "
        L"ToolTipService.ToolTip=\"Lower the preamp just enough that boosted bands can't distort\"/>"
        L"<Button x:Name=\"OvertoneEqReset\" Grid.Column=\"3\" Content=\"Reset\" CornerRadius=\"8\" ToolTipService.ToolTip=\"Every band back to 0\"/></Grid>"
        L"<Border CornerRadius=\"12\" Padding=\"14,16\" BorderThickness=\"1\" BorderBrush=\"#1FFFFFFF\" Background=\"#0AFFFFFF\">"
        L"<Grid x:Name=\"OvertoneEqPanel\"><Grid.Resources><Style x:Key=\"Fader\" TargetType=\"Slider\">"
        L"<Setter Property=\"Minimum\" Value=\"-12\"/><Setter Property=\"Maximum\" Value=\"12\"/><Setter Property=\"StepFrequency\" Value=\"0.5\"/>"
        L"<Setter Property=\"SmallChange\" Value=\"0.5\"/><Setter Property=\"LargeChange\" Value=\"3\"/><Setter Property=\"Orientation\" Value=\"Vertical\"/>"
        L"<Setter Property=\"IsThumbToolTipEnabled\" Value=\"False\"/><Setter Property=\"UseSystemFocusVisuals\" Value=\"True\"/>"
        L"<Setter Property=\"HorizontalAlignment\" Value=\"Stretch\"/><Setter Property=\"VerticalAlignment\" Value=\"Stretch\"/>"
        L"<Setter Property=\"Template\"><Setter.Value><ControlTemplate TargetType=\"Slider\">"  // Apple's own slider look never reaches these
        L"<Grid x:Name=\"VerticalTemplate\" Background=\"Transparent\"><Grid.RowDefinitions><RowDefinition Height=\"*\"/><RowDefinition Height=\"Auto\"/>"
        L"<RowDefinition Height=\"Auto\"/></Grid.RowDefinitions>"
        L"<Rectangle x:Name=\"VerticalTrackRect\" Grid.RowSpan=\"3\" Width=\"3\" RadiusX=\"1.5\" RadiusY=\"1.5\" Fill=\"#30808080\"/>"
        L"<Rectangle x:Name=\"VerticalDecreaseRect\" Grid.Row=\"2\" Width=\"3\" Fill=\"Transparent\"/>"
        L"<Thumb x:Name=\"VerticalThumb\" Grid.Row=\"1\" Width=\"30\" Height=\"" + std::to_wstring(int(kEqKnob)) + L"\" "
        L"AutomationProperties.AccessibilityView=\"Raw\"><Thumb.Template><ControlTemplate TargetType=\"Thumb\">"
        L"<Border CornerRadius=\"4\" Background=\"{ThemeResource AccentFillColorDefaultBrush}\"><Border Height=\"2\" Margin=\"7,0\" CornerRadius=\"1\" "
        L"VerticalAlignment=\"Center\" Background=\"{ThemeResource TextOnAccentFillColorPrimaryBrush}\"/></Border>"
        L"</ControlTemplate></Thumb.Template></Thumb></Grid></ControlTemplate></Setter.Value></Setter></Style></Grid.Resources>"
        L"<Grid.RowDefinitions><RowDefinition Height=\"24\"/><RowDefinition Height=\"" + std::to_wstring(int(kEqHeight)) + L"\"/><RowDefinition Height=\"26\"/></Grid.RowDefinitions>"
        L"<Grid.ColumnDefinitions><ColumnDefinition Width=\"34\"/><ColumnDefinition Width=\"1.3*\"/><ColumnDefinition Width=\"17\"/>";
    for (int i = 0; i < 10; ++i) x += L"<ColumnDefinition/>";
    x += L"</Grid.ColumnDefinitions>";
    for (int db : {12, 6, 0, -6, -12}) {
        const std::wstring y = std::to_wstring(int(EqY(db)));
        x += L"<Border Grid.Row=\"1\" Grid.Column=\"1\" Grid.ColumnSpan=\"12\" Height=\"1\" VerticalAlignment=\"Top\" Margin=\"0," + y +
             L",0,0\" Background=\"" + (db ? L"#18808080" : L"#50808080") + L"\"/>"
             L"<TextBlock Grid.Row=\"1\" FontSize=\"11\" Opacity=\"0.55\" VerticalAlignment=\"Top\" Margin=\"0," + std::to_wstring(int(EqY(db)) - 8) +
             L",0,-20\" Text=\"" + (db > 0 ? L"+" : L"") + std::to_wstring(db) + L"\"/>";
    }
    x += L"<Border Grid.Row=\"0\" Grid.RowSpan=\"3\" Grid.Column=\"2\" Width=\"1\" Background=\"#30808080\"/>"
         L"<Grid x:Name=\"OvertoneEqGraph\" Grid.Row=\"1\" Grid.Column=\"3\" Grid.ColumnSpan=\"10\" IsHitTestVisible=\"False\">"
         L"<Path x:Name=\"OvertoneEqFill\" Fill=\"{ThemeResource AccentFillColorDefaultBrush}\" Opacity=\"0.16\"/>"
         L"<Path x:Name=\"OvertoneEqLine\" Stroke=\"{ThemeResource AccentFillColorDefaultBrush}\" StrokeThickness=\"2\" Opacity=\"0.8\"/></Grid>";
    for (int i = 0; i <= 10; ++i) {
        const std::wstring n = std::to_wstring(i), cell = L"Grid.Column=\"" + std::to_wstring(i ? i + 2 : 1) + L"\" ";
        x += L"<TextBlock x:Name=\"OvertoneEqValue" + n + L"\" " + cell + L"FontSize=\"12\" HorizontalAlignment=\"Center\"/>"
             L"<Slider x:Name=\"OvertoneEqBand" + n + L"\" Grid.Row=\"1\" " + cell + L"Tag=\"" + n + L"\" Style=\"{StaticResource Fader}\" "
             L"AutomationProperties.Name=\"" + kBands[i] + (i ? L" hertz" : L"") + L"\"/>"
             L"<TextBlock Grid.Row=\"2\" " + cell + L"FontSize=\"12\" Opacity=\"0.65\" HorizontalAlignment=\"Center\" VerticalAlignment=\"Bottom\" Text=\"" + kBands[i] + L"\"/>";
    }
    return x + L"</Grid></Border>"
        L"<TextBlock x:Name=\"OvertoneEqPeak\" FontSize=\"13\" Opacity=\"0.65\" TextWrapping=\"Wrap\"/>"
        L"<StackPanel Orientation=\"Horizontal\" Spacing=\"10\"><TextBox x:Name=\"OvertoneEqName\" Width=\"220\" MaxLength=\"40\" PlaceholderText=\"Name this preset\" "
        L"AutomationProperties.Name=\"Preset name\"/>"
        L"<Button x:Name=\"OvertoneEqSave\" Content=\"Save preset\" CornerRadius=\"8\"/>"
        L"<Button x:Name=\"OvertoneEqDelete\" Content=\"Delete preset\" CornerRadius=\"8\" IsEnabled=\"False\"/></StackPanel>"
        L"</StackPanel></Grid>";
}

// Apple Music's own switches, some of them hidden away in its settings or menus.
struct QuickToggle {
    const wchar_t *name, *label;
    bool (*get)(const amp::IAppSettings&);
    void (*set)(const amp::IAppSettings&, bool);
};
// A null group is an access violation, not an exception: Need turns it into one.
template <typename T>
T Need(T group) {
    if (!group) throw winrt::hresult_error(E_POINTER);
    return group;
}
#define OT_QUICK(group, property)                                      \
    [](const amp::IAppSettings& a) { return Need(a.group()).property(); }, \
        [](const amp::IAppSettings& a, bool on) { Need(a.group()).property(on); }
const QuickToggle kQuick[] = {
    {L"OvertoneQuickCrossfade", L"Crossfade between songs", OT_QUICK(PlaybackSettings, CrossfadeSongs)},
    {L"OvertoneQuickSoundCheck", L"Sound Check: play every song at the same volume", OT_QUICK(PlaybackSettings, SoundCheck)},
    {L"OvertoneQuickEnhancer", L"Sound Enhancer", OT_QUICK(PlaybackSettings, SoundEnhancer)},
    {L"OvertoneQuickHistory", L"Listening history: off keeps what you play out of your recommendations", OT_QUICK(PlaybackSettings, ListeningHistory)},
    {L"OvertoneQuickNotify", L"Notification when the song changes", OT_QUICK(PlaybackSettings, SongChangeNotification)},
    {L"OvertoneQuickTranslation", L"Lyric translations", OT_QUICK(GeneralSettings, ShowLyricsTranslation)},
    {L"OvertoneQuickPronunciation", L"Lyric pronunciation", OT_QUICK(GeneralSettings, ShowLyricsPronunciation)},
    {L"OvertoneQuickArt", L"Animated artwork", OT_QUICK(GeneralSettings, AnimatedArt)},
    {L"OvertoneQuickMini", L"Keep the MiniPlayer on top", OT_QUICK(GeneralSettings, KeepMiniplayerOnTop)},
};
#undef OT_QUICK

// Apple's own sliders and lists, with the ranges its settings page uses.
struct AppleSlider {
    const wchar_t* name;
    int low, high;
    int (*get)(const amp::IPlaybackSettings&);
    void (*set)(const amp::IPlaybackSettings&, int);
};
const AppleSlider kSliders[] = {
    {L"OvertoneCrossfadeLength", 1, 12, [](const amp::IPlaybackSettings& p) { return int(p.CrossfadeValue()); },
     [](const amp::IPlaybackSettings& p, int v) { p.CrossfadeValue(v); }},
    {L"OvertoneEnhancerLevel", 0, 255, [](const amp::IPlaybackSettings& p) { return int(p.SoundEnhancerValue()); },
     [](const amp::IPlaybackSettings& p, int v) { p.SoundEnhancerValue(v); }},
};
struct AppleChoice {
    const wchar_t* name;
    int (*get)(const amp::IPlaybackSettings&);
    void (*set)(const amp::IPlaybackSettings&, int);
};
const AppleChoice kChoices[] = {
    // lossless qualities count only while Apple's separate Lossless switch is on
    {L"OvertoneQuality", [](const amp::IPlaybackSettings& p) { return p.LosslessAudio() ? int(p.StreamingAudioQuality()) : 1; },
     [](const amp::IPlaybackSettings& p, int v) {
         if (v > 1) p.LosslessAudio(true);
         p.StreamingAudioQuality(amp::PSAudioQuality(v));
     }},
    {L"OvertoneAtmos", [](const amp::IPlaybackSettings& p) { return int(p.DolbyAtmosSetting()); },
     [](const amp::IPlaybackSettings& p, int v) { p.DolbyAtmosSetting(amp::PSDolbyAtmosSetting(v)); }},
};

amp::IAppSettings AppleSettings() {
    auto provider = winrt::AMP::UI::Views::UIBroker::ServiceProvider();
    return provider ? provider.AppSettings() : nullptr;
}

// One of kQuick, or all of them that are not in the Sound section.
std::wstring QuickXaml(std::wstring_view only = {}) {
    std::wstring x;
    for (auto const& q : kQuick) {
        const std::wstring_view name = q.name;
        const bool sound = name == L"OvertoneQuickCrossfade" || name == L"OvertoneQuickSoundCheck" || name == L"OvertoneQuickEnhancer";
        if (only.empty() ? !sound : name == only)
            x += std::wstring(L"<ToggleSwitch x:Name=\"") + q.name + L"\" Header=\"" + q.label + L"\"/>";
    }
    return x;
}

std::wstring VisualizerXaml() {
    auto items = [](auto const& list) {
        std::wstring x;
        for (auto const& item : list) x += std::wstring(L"<ComboBoxItem Content=\"") + item.label + L"\" Tag=\"" + item.tag + L"\"/>";
        return x;
    };
    return L"<TextBlock Text=\"Visualizer\" FontSize=\"20\" FontWeight=\"SemiBold\" Margin=\"0,26,0,6\"/>"
           L"<StackPanel Orientation=\"Horizontal\" Spacing=\"32\">"
           L"<ComboBox x:Name=\"OvertoneVizStyle\" Header=\"Style\" MinWidth=\"210\">" + items(ot::vizlook::kStyles) +
           L"</ComboBox><ComboBox x:Name=\"OvertoneVizColors\" Header=\"Colors\" MinWidth=\"190\">" + items(ot::vizlook::kColors) +
           L"</ComboBox></StackPanel>"
           L"<ToggleSwitch x:Name=\"OvertoneVizWindow\" Header=\"Floating visualizer: its own window that stays on top. Drag it anywhere, or resize it by its edges\" Margin=\"0,8,0,0\"/>";
}

std::wstring SoundXaml() {
    return L"<TextBlock Text=\"Sound\" FontSize=\"20\" FontWeight=\"SemiBold\" Margin=\"0,26,0,6\"/>"
           L"<StackPanel Orientation=\"Horizontal\" Spacing=\"32\">"
           L"<ComboBox x:Name=\"OvertoneQuality\" Header=\"Streaming quality\" MinWidth=\"230\">"
           L"<ComboBoxItem Content=\"High quality (AAC 256 kbps)\" Tag=\"1\"/><ComboBoxItem Content=\"Lossless (up to 48 kHz)\" Tag=\"2\"/>"
           L"<ComboBoxItem Content=\"Hi-Res Lossless (up to 192 kHz)\" Tag=\"3\"/></ComboBox>"
           L"<ComboBox x:Name=\"OvertoneAtmos\" Header=\"Dolby Atmos\" MinWidth=\"150\">"
           L"<ComboBoxItem Content=\"Automatic\" Tag=\"1\"/><ComboBoxItem Content=\"Always on\" Tag=\"2\"/>"
           L"<ComboBoxItem Content=\"Off\" Tag=\"3\"/></ComboBox></StackPanel>" +
           QuickXaml(L"OvertoneQuickCrossfade") +
           L"<Slider x:Name=\"OvertoneCrossfadeLength\" Header=\"Crossfade length, 1 to 12 seconds\" Minimum=\"1\" Maximum=\"12\" "
           L"StepFrequency=\"1\" Width=\"300\" HorizontalAlignment=\"Left\"/>" +
           QuickXaml(L"OvertoneQuickEnhancer") +
           L"<Slider x:Name=\"OvertoneEnhancerLevel\" Header=\"Sound Enhancer strength, low to high\" Minimum=\"0\" Maximum=\"255\" "
           L"StepFrequency=\"5\" IsThumbToolTipEnabled=\"False\" Width=\"300\" HorizontalAlignment=\"Left\"/>" +
           QuickXaml(L"OvertoneQuickSoundCheck");
}

std::wstring PageXaml() {
    return std::wstring(L"<Grid " OT_XMLNS L"x:Name=\"OvertonePage\" Background=\"Transparent\" Visibility=\"Collapsed\">"
           L"<ScrollViewer x:Name=\"OvertonePageScroll\" HorizontalScrollMode=\"Disabled\" VerticalScrollBarVisibility=\"Auto\">"
           L"<StackPanel x:Name=\"OvertonePageBody\" Padding=\"40,97,40,48\">"
           L"<TextBlock x:Name=\"OvertonePageTitle\" Text=\"Themes\" FontSize=\"34\" FontWeight=\"Bold\"/>"
           L"<SelectorBar x:Name=\"OvertoneTabs\" Margin=\"-12,10,0,22\">"
           // own labels: the built-in one picks up Apple's icon font
           L"<SelectorBarItem x:Name=\"OvertoneTabThemes\" IsSelected=\"True\"><SelectorBarItem.Child>"
           L"<TextBlock Text=\"Themes\" FontFamily=\"Segoe UI Variable Text\" FontSize=\"14\" Margin=\"12,6\"/></SelectorBarItem.Child></SelectorBarItem>"
           L"<SelectorBarItem x:Name=\"OvertoneTabEq\"><SelectorBarItem.Child>"
           L"<TextBlock Text=\"Equalizer\" FontFamily=\"Segoe UI Variable Text\" FontSize=\"14\" Margin=\"12,6\"/></SelectorBarItem.Child></SelectorBarItem>"
           L"<SelectorBarItem x:Name=\"OvertoneTabSettings\"><SelectorBarItem.Child>"
           L"<TextBlock Text=\"Settings\" FontFamily=\"Segoe UI Variable Text\" FontSize=\"14\" Margin=\"12,6\"/></SelectorBarItem.Child></SelectorBarItem></SelectorBar>"
           // ---- Themes tab
           L"<StackPanel x:Name=\"OvertoneThemesTab\">"
           L"<TextBlock FontSize=\"14\" Opacity=\"0.65\" Margin=\"0,0,0,26\" TextWrapping=\"Wrap\" "
           L"Text=\"Restyle Apple Music. Pick a theme and it applies instantly; turning Overtone off puts everything back.\"/>"
           L"<TextBlock Text=\"Overtone themes\" FontSize=\"20\" FontWeight=\"SemiBold\" Margin=\"0,0,0,14\"/>"
           L"<VariableSizedWrapGrid x:Name=\"OvertoneCards\" Orientation=\"Horizontal\"/>"
           L"<TextBlock Text=\"Original\" FontSize=\"20\" FontWeight=\"SemiBold\" Margin=\"0,14,0,14\"/>"
           L"<VariableSizedWrapGrid x:Name=\"OvertoneOriginal\" Orientation=\"Horizontal\"/>"
           L"<TextBlock Text=\"Make your own\" FontSize=\"20\" FontWeight=\"SemiBold\" Margin=\"0,14,0,8\"/>"
           L"<TextBlock FontSize=\"14\" Opacity=\"0.65\" TextWrapping=\"Wrap\" Margin=\"0,0,0,14\" "
           L"Text=\"Themes are .css files in Overtone's themes folder. Copy one, change the colors, save, and it updates live.\"/>"
           L"<Button x:Name=\"OvertoneFolder\" Content=\"Open themes folder\" CornerRadius=\"8\" Padding=\"14,7\"/>"
           L"</StackPanel>"
           + EqXaml() +
           // ---- Settings tab
           L"<StackPanel x:Name=\"OvertoneSettingsTab\" Visibility=\"Collapsed\" Spacing=\"6\" MaxWidth=\"720\" HorizontalAlignment=\"Left\">"
           L"<TextBlock Text=\"Smart Shuffle\" FontSize=\"20\" FontWeight=\"SemiBold\"/>"
           L"<TextBlock FontSize=\"13\" Opacity=\"0.65\" TextWrapping=\"Wrap\" Margin=\"0,0,0,8\" Text=\"Shuffles your queue and mixes in "
           L"Apple's own Autoplay picks every few songs, like Spotify's Smart Shuffle. A dot under the sparkle button marks them; "
           L"turning it off removes them again.\"/>"
           L"<ToggleSwitch x:Name=\"OvertoneSmart\" Header=\"Smart Shuffle\"/>"
           L"<StackPanel Orientation=\"Horizontal\" Spacing=\"32\" Margin=\"0,6,0,0\">"
           L"<ComboBox x:Name=\"OvertoneEvery\" Header=\"Mix in a song\" MinWidth=\"190\">"
           L"<ComboBoxItem Content=\"After every 2 songs\" Tag=\"2\"/><ComboBoxItem Content=\"After every 3 songs\" Tag=\"3\"/>"
           L"<ComboBoxItem Content=\"After every 4 songs\" Tag=\"4\"/><ComboBoxItem Content=\"After every 5 songs\" Tag=\"5\"/></ComboBox>"
           L"</StackPanel>"
           L"<TextBlock Text=\"Playback\" FontSize=\"20\" FontWeight=\"SemiBold\" Margin=\"0,26,0,6\"/>"
           L"<StackPanel Orientation=\"Horizontal\" Spacing=\"32\">"
           L"<ComboBox x:Name=\"OvertoneSleep\" Header=\"Sleep timer\" MinWidth=\"150\">"
           L"<ComboBoxItem Content=\"Off\" Tag=\"0\"/><ComboBoxItem Content=\"15 minutes\" Tag=\"15\"/>"
           L"<ComboBoxItem Content=\"30 minutes\" Tag=\"30\"/><ComboBoxItem Content=\"45 minutes\" Tag=\"45\"/>"
           L"<ComboBoxItem Content=\"1 hour\" Tag=\"60\"/><ComboBoxItem Content=\"2 hours\" Tag=\"120\"/></ComboBox>"
           L"<ComboBox x:Name=\"OvertoneSpeed\" Header=\"Speed\" MinWidth=\"110\">"
           L"<ComboBoxItem Content=\"0.75x\" Tag=\"0.75\"/><ComboBoxItem Content=\"1x\" Tag=\"1\"/>"
           L"<ComboBoxItem Content=\"1.25x\" Tag=\"1.25\"/><ComboBoxItem Content=\"1.5x\" Tag=\"1.5\"/></ComboBox>"
           L"</StackPanel>"
           L"<TextBlock FontSize=\"13\" Opacity=\"0.65\" Margin=\"0,6,0,0\" Text=\"The sleep timer fades the music out over its last 30 seconds.\"/>"
           L"<ToggleSwitch x:Name=\"OvertoneLyrics\" Header=\"Floating lyrics: the line being sung, in a small window that stays on top\" Margin=\"0,12,0,0\"/>"
           L"<ToggleSwitch x:Name=\"OvertoneArt\" Header=\"Moving colors: your theme's colors drifting behind the lyrics and Playing Next\"/>"
           L"<ToggleSwitch x:Name=\"OvertoneDiscord\" Header=\"Discord status: show the song you're playing in Discord\"/>"
           L"<ToggleSwitch x:Name=\"OvertoneAutoStart\" Header=\"Start with Apple Music: load Overtone by itself whenever you open Apple Music\"/>"
           L"<ToggleSwitch x:Name=\"OvertonePreview\" Header=\"Preview mode: hide your account and fake the playlist names, for screenshots\"/>"
           + VisualizerXaml() + SoundXaml() +
           L"<TextBlock Text=\"Quick toggles\" FontSize=\"20\" FontWeight=\"SemiBold\" Margin=\"0,26,0,0\"/>"
           L"<TextBlock FontSize=\"13\" Opacity=\"0.65\" TextWrapping=\"Wrap\" Margin=\"0,0,0,8\" Text=\"Apple Music's own settings, in one place. "
           L"They stay as you set them when Overtone is off.\"/>"
           + QuickXaml() +
           L"<TextBlock Text=\"Overtone\" FontSize=\"20\" FontWeight=\"SemiBold\" Margin=\"0,26,0,6\"/>"
           L"<TextBlock FontSize=\"13\" Opacity=\"0.65\" TextWrapping=\"Wrap\" Margin=\"0,0,0,10\" Text=\"Turning Overtone off puts "
           L"Apple Music back exactly as it was, until you run overtone.exe again.\"/>"
           L"<StackPanel Orientation=\"Horizontal\" Spacing=\"10\">"
           L"<Button x:Name=\"OvertoneFolder2\" Content=\"Open themes folder\" CornerRadius=\"8\" Padding=\"14,7\"/>"
           L"<Button x:Name=\"OvertoneOff\" Content=\"Turn off Overtone\" CornerRadius=\"8\" Padding=\"14,7\"/>"
           L"</StackPanel></StackPanel>"
           L"</StackPanel></ScrollViewer></Grid>");
}

// Fades an element in and slides it up a little, on the compositor (no layout work, so it stays smooth).
void AnimateIn(const mux::UIElement& element, float rise = 14.0f) {
    try {
        auto visual = mux::Hosting::ElementCompositionPreview::GetElementVisual(element);
        auto compositor = visual.Compositor();
        mux::Hosting::ElementCompositionPreview::SetIsTranslationEnabled(element, true);
        auto ease = compositor.CreateCubicBezierEasingFunction({0.1f, 0.9f}, {0.2f, 1.0f});
        auto fade = compositor.CreateScalarKeyFrameAnimation();
        fade.InsertKeyFrame(0.0f, 0.0f);
        fade.InsertKeyFrame(1.0f, 1.0f, ease);
        fade.Duration(std::chrono::milliseconds(260));
        auto slide = compositor.CreateVector3KeyFrameAnimation();
        slide.InsertKeyFrame(0.0f, {0.0f, rise, 0.0f});
        slide.InsertKeyFrame(1.0f, {0.0f, 0.0f, 0.0f}, ease);
        slide.Duration(std::chrono::milliseconds(320));
        visual.StartAnimation(L"Opacity", fade);
        visual.StartAnimation(L"Translation", slide);
    } catch (...) {
    }
}

// A theme card: a miniature Apple Music window drawn in the theme's own colors, then its name.
std::wstring CardXaml(const std::wstring& title, const std::wstring& desc, bool active, bool glass) {
    // Our own template: the theme's (and Apple's) button styling never reaches the card.
    return std::wstring(L"<Button " OT_XMLNS L"x:Name=\"OvertoneCard\" Width=\"" OT_CARD_W L"\" Height=\"" OT_CARD_H L"\" Padding=\"0\" "
           L"BorderThickness=\"1\" BorderBrush=\"#1FFFFFFF\" Background=\"#0AFFFFFF\" "
           L"HorizontalContentAlignment=\"Stretch\" VerticalContentAlignment=\"Stretch\">"
           L"<Button.Template><ControlTemplate TargetType=\"Button\">"
           L"<Grid CornerRadius=\"14\" Background=\"{TemplateBinding Background}\" BorderBrush=\"{TemplateBinding BorderBrush}\" "
           L"BorderThickness=\"{TemplateBinding BorderThickness}\">"
           L"<VisualStateManager.VisualStateGroups><VisualStateGroup x:Name=\"CommonStates\"><VisualState x:Name=\"Normal\"/>"
           L"<VisualState x:Name=\"PointerOver\"><VisualState.Setters><Setter Target=\"Hover.Opacity\" Value=\"1\"/></VisualState.Setters></VisualState>"
           L"<VisualState x:Name=\"Pressed\"><VisualState.Setters><Setter Target=\"Hover.Opacity\" Value=\"0.4\"/></VisualState.Setters></VisualState>"
           L"<VisualState x:Name=\"Disabled\"/></VisualStateGroup></VisualStateManager.VisualStateGroups>"
           L"<ContentPresenter Content=\"{TemplateBinding Content}\" HorizontalContentAlignment=\"Stretch\" VerticalContentAlignment=\"Stretch\"/>"
           L"<Border x:Name=\"Hover\" CornerRadius=\"13\" Background=\"#12FFFFFF\" Opacity=\"0\" IsHitTestVisible=\"False\"/>"
           L"</Grid></ControlTemplate></Button.Template>"
           L"<Grid><Grid.RowDefinitions><RowDefinition Height=\"152\"/><RowDefinition Height=\"*\"/></Grid.RowDefinitions>"
           L"<Grid x:Name=\"Desk\" CornerRadius=\"13,13,0,0\">"
           L"<Grid x:Name=\"Win\" CornerRadius=\"") + (glass ? L"8\" BorderThickness=\"1\" BorderBrush=\"#26FFFFFF\" Margin=\"14\"" : L"13,13,0,0\"") +
           L"><Grid.ColumnDefinitions><ColumnDefinition Width=\"54\"/><ColumnDefinition Width=\"*\"/></Grid.ColumnDefinitions>"
           L"<Grid.RowDefinitions><RowDefinition Height=\"24\"/><RowDefinition Height=\"*\"/></Grid.RowDefinitions>"
           L"<Border x:Name=\"Pane\" Grid.RowSpan=\"2\"/>"
           L"<StackPanel Grid.RowSpan=\"2\" Margin=\"8,32,8,0\" Spacing=\"8\">"
           L"<Border x:Name=\"Sel\" Height=\"6\" CornerRadius=\"3\"/>"
           L"<Border x:Name=\"L1\" Height=\"5\" Width=\"30\" CornerRadius=\"2.5\" HorizontalAlignment=\"Left\"/>"
           L"<Border x:Name=\"L2\" Height=\"5\" Width=\"24\" CornerRadius=\"2.5\" HorizontalAlignment=\"Left\"/>"
           L"<Border x:Name=\"L3\" Height=\"5\" Width=\"34\" CornerRadius=\"2.5\" HorizontalAlignment=\"Left\"/></StackPanel>"
           L"<Border x:Name=\"Bar\" Grid.Column=\"1\"/>"
           L"<Border x:Name=\"Lcd\" Grid.Column=\"1\" Width=\"64\" Height=\"12\" CornerRadius=\"4\"/>"
           L"<Grid Grid.Column=\"1\" Grid.Row=\"1\" Margin=\"10\" ColumnSpacing=\"8\" RowSpacing=\"8\">"
           L"<Grid.ColumnDefinitions><ColumnDefinition/><ColumnDefinition/></Grid.ColumnDefinitions>"
           L"<Grid.RowDefinitions><RowDefinition/><RowDefinition/></Grid.RowDefinitions>"
           L"<Border x:Name=\"T1\" CornerRadius=\"4\"/><Border x:Name=\"T2\" Grid.Column=\"1\" CornerRadius=\"4\"/>"
           L"<Border x:Name=\"T3\" Grid.Row=\"1\" CornerRadius=\"4\"/><Border x:Name=\"T4\" Grid.Row=\"1\" Grid.Column=\"1\" CornerRadius=\"4\"/>"
           L"</Grid></Grid></Grid>"
           L"<Border Grid.Row=\"1\" Height=\"1\" VerticalAlignment=\"Top\" Background=\"#14FFFFFF\"/>"
           L"<Grid Grid.Row=\"1\" Margin=\"14,11,14,12\" RowSpacing=\"3\" VerticalAlignment=\"Top\">"
           L"<Grid.RowDefinitions><RowDefinition Height=\"Auto\"/><RowDefinition Height=\"Auto\"/></Grid.RowDefinitions>"
           L"<TextBlock x:Name=\"CardTitle\" Text=\"" + XmlEscape(title) +
           L"\" FontSize=\"15\" FontWeight=\"SemiBold\" Margin=\"0,0,64,0\" TextTrimming=\"CharacterEllipsis\"/>"
           L"<Border x:Name=\"Badge\" HorizontalAlignment=\"Right\" VerticalAlignment=\"Center\" CornerRadius=\"9\" Padding=\"8,1,8,2\" Visibility=\"" +
           (active ? L"Visible" : L"Collapsed") +
           L"\"><RichTextBlock x:Name=\"BadgeText\" FontSize=\"11\" FontWeight=\"SemiBold\" IsTextSelectionEnabled=\"False\">"
           L"<Paragraph>Active</Paragraph></RichTextBlock></Border>"
           L"<TextBlock Grid.Row=\"1\" Text=\"" + XmlEscape(desc) +
           L"\" FontSize=\"12\" Opacity=\"0.65\" TextWrapping=\"Wrap\" MaxLines=\"2\" TextTrimming=\"CharacterEllipsis\"/>"
           L"</Grid></Grid></Button>";
}

muxm::Brush VarBrush(const ot::Theme& t, std::initializer_list<const wchar_t*> names, const wchar_t* fallback) {
    for (auto n : names) {
        std::wstring v = t.Var(n);
        if (!v.empty())
            if (auto b = BrushFrom(v)) return b;
    }
    return BrushFrom(fallback);
}

muxc::Button MakeCard(const std::wstring& name, const ot::Theme& t, bool active) {
    const bool glass = !t.Var(L"backdrop").empty();
    const std::wstring title = t.Var(L"title").empty() ? name : t.Var(L"title");
    auto card = Load<muxc::Button>(CardXaml(title, t.Var(L"desc"), active, glass));
    auto set = [&](const wchar_t* part, const muxm::Brush& b) {
        if (auto border = Named<muxc::Border>(card, part)) border.Background(b);
        else if (auto panel = Named<muxc::Panel>(card, part)) panel.Background(b);
    };
    auto bg = VarBrush(t, {L"bg"}, L"#FF1C1C1C");
    auto pane = VarBrush(t, {L"pane", L"bg"}, L"#FF262626");
    auto accent = VarBrush(t, {L"accent"}, L"#FFFA2D48");
    set(L"Desk", glass ? VarBrush(t, {L"desktop"}, kGlassDesktop) : bg);
    set(L"Win", glass ? VarBrush(t, {L"bg"}, L"#33000000") : bg);
    set(L"Pane", pane);
    set(L"Bar", VarBrush(t, {L"bar", L"pane", L"bg"}, L"#FF1C1C1C"));
    set(L"Lcd", VarBrush(t, {L"card"}, L"#1FFFFFFF"));
    auto card1 = VarBrush(t, {L"card"}, L"#1FFFFFFF");
    for (auto part : {L"T1", L"T2", L"T3", L"T4"}) set(part, card1);
    set(L"Sel", accent);

    Color text{255, 255, 255, 255};
    ParseColor(t.Var(L"text"), text);
    text.A = 0x66;
    for (auto part : {L"L1", L"L2", L"L3"}) set(part, muxm::SolidColorBrush(text));

    set(L"Badge", accent);
    Color a{255, 250, 45, 72};
    ParseColor(t.Var(L"accent"), a);
    const double lum = 0.2126 * a.R + 0.7152 * a.G + 0.0722 * a.B;
    if (auto badge = Named<muxc::RichTextBlock>(card, L"BadgeText"))
        badge.Foreground(muxm::SolidColorBrush(lum > 150 ? Color{255, 0, 0, 0} : Color{255, 255, 255, 255}));
    if (active) card.BorderBrush(accent);

    card.Click([name](wf::IInspectable const&, mux::RoutedEventArgs const&) {
        try {
            Write(L"themes page: '%s'", name.c_str());
            ot::core::SetActiveTheme(name);
        } catch (...) {
        }
    });
    return card;
}

void SetCardActive(const muxc::Button& card, const muxm::Brush& accent, bool active) {
    if (!card) return;
    if (auto badge = Named<muxc::Border>(card, L"Badge")) badge.Visibility(active ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    card.BorderBrush(active && accent ? accent : muxm::SolidColorBrush(Color{0x1F, 255, 255, 255}));
}

// Builds the card for one placeholder (first time it comes near the screen).
void BuildCard(UiState::CardSlot& slot, bool active) {
    if (slot.card || !slot.holder) return;
    ot::Theme t = ot::ParseTheme(ot::core::ReadTextFile(slot.path.wstring()));
    slot.accent = VarBrush(t, {L"accent"}, L"#FFFA2D48");
    slot.card = MakeCard(slot.name, t, active);
    slot.holder.Children().Append(slot.card);
    AnimateIn(slot.card, 8.0f);
}

// Lays out one placeholder per theme the first time, or when the themes folder changes; after that only the
// "Active" marks are updated, so opening the page and picking a theme stay instant.
void FillCards(UiState& s) {
    if (!s.page) return;
    auto cards = Named<muxc::Panel>(s.page, L"OvertoneCards");
    auto original = Named<muxc::Panel>(s.page, L"OvertoneOriginal");
    if (!cards || !original) return;
    const std::wstring active = ot::core::ActiveThemeName();

    std::vector<std::pair<std::wstring, fs::path>> files;  // sorted by name
    std::wstring signature;
    std::error_code ec;
    for (auto& f : fs::directory_iterator(ot::core::DataDir() + L"\\themes", ec)) {
        if (f.path().extension() != L".css") continue;
        files.emplace_back(Lower(f.path().stem().wstring()), f.path());
    }
    std::sort(files.begin(), files.end());
    for (auto& [key, path] : files)
        signature += path.filename().wstring() + L"|" + std::to_wstring(fs::last_write_time(path, ec).time_since_epoch().count()) + L";";

    if (signature != s.cardsSignature) {
        for (auto& slot : s.slots)
            if (slot.holder && slot.token) slot.holder.EffectiveViewportChanged(slot.token);
        s.slots.clear();
        cards.Children().Clear();
        s.cardsSignature = signature;
        for (auto& [key, path] : files) {
            UiState::CardSlot slot;
            slot.name = path.stem().wstring();
            slot.path = path;
            slot.holder = Load<muxc::Grid>(L"<Grid " OT_XMLNS L"Width=\"" OT_CARD_W L"\" Height=\"" OT_CARD_H L"\" Margin=\"0,0,16,16\" CornerRadius=\"14\" "
                                           L"Background=\"#08FFFFFF\"/>");
            cards.Children().Append(slot.holder);
            s.slots.push_back(std::move(slot));
        }
        for (size_t i = 0; i < s.slots.size(); ++i)
            s.slots[i].token = s.slots[i].holder.EffectiveViewportChanged([i](mux::FrameworkElement const& sender, auto const& args) {
                try {
                    auto& st = State();
                    if (i >= st.slots.size() || st.slots[i].holder != sender || st.slots[i].card) return;
                    const auto view = args.EffectiveViewport();
                    const double h = sender.ActualHeight(), lead = 400;  // build a little before it shows
                    if (view.Width <= 0 || view.Y > h + lead || view.Y + view.Height < -lead) return;
                    BuildCard(st.slots[i], st.slots[i].name == ot::core::ActiveThemeName());
                    sender.EffectiveViewportChanged(st.slots[i].token);
                    st.slots[i].token = {};
                } catch (...) {
                }
            });
    }
    for (auto& slot : s.slots) SetCardActive(slot.card, slot.accent, slot.name == active);

    if (!s.originalCard) {
        ot::Theme apple;
        apple.vars = {{L"title", L"Apple Music"}, {L"desc", L"The original look, untouched"}, {L"bg", L"#FF1C1C1C"},
                      {L"pane", L"#FF262626"},    {L"bar", L"#FF1C1C1C"},                       {L"card", L"#FF2E2E2E"},
                      {L"accent", L"#FF0091FF"},  {L"text", L"#FFFFFFFF"}};
        s.originalCard = MakeCard(L"none", apple, active == L"none");
        s.originalCard.Margin({0, 0, 16, 16});
        original.Children().Append(s.originalCard);
    }
    SetCardActive(s.originalCard, muxm::SolidColorBrush(Color{255, 0, 0x91, 0xFF}), active == L"none");
}

// Shows one tab of the page, by the name of its SelectorBarItem.
void ShowTab(UiState& s, std::wstring_view tab) {
    static const struct { const wchar_t *tab, *body, *title; } kTabs[] = {
        {L"OvertoneTabThemes", L"OvertoneThemesTab", L"Themes"},
        {L"OvertoneTabEq", L"OvertoneEqTab", L"Equalizer"},
        {L"OvertoneTabSettings", L"OvertoneSettingsTab", L"Settings"},
    };
    if (!s.page) return;
    for (auto const& t : kTabs) {
        auto body = Named<mux::FrameworkElement>(s.page, t.body);
        if (!body) continue;
        body.Visibility(tab == t.tab ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        if (tab != t.tab) continue;
        if (auto title = Named<muxc::TextBlock>(s.page, L"OvertonePageTitle")) title.Text(t.title);
        AnimateIn(body);
    }
}

// The line through the knobs, or (closed) the area between it and 0 dB.
muxm::PathGeometry EqCurve(const ot::extras::EqLevels& eq, double width, bool closed) {
    auto point = [&](size_t band) { return wf::Point{float((band + 0.5) * width / 10), float(EqY(eq[band + 1]))}; };
    auto lineTo = [](wf::Point p) { muxm::LineSegment l; l.Point(p); return l; };
    const float zero = float(EqY(0));
    muxm::PathFigure figure;
    figure.IsClosed(closed);
    figure.StartPoint(closed ? wf::Point{point(0).X, zero} : point(0));
    if (closed) figure.Segments().Append(lineTo(point(0)));
    for (size_t i = 1; i < 10; ++i) {  // level at every knob, so it never swings past one
        const auto from = point(i - 1), to = point(i);
        const float middle = (from.X + to.X) / 2;
        muxm::BezierSegment b;
        b.Point1({middle, from.Y});
        b.Point2({middle, to.Y});
        b.Point3(to);
        figure.Segments().Append(b);
    }
    if (closed) figure.Segments().Append(lineTo({point(9).X, zero}));
    muxm::PathGeometry geometry;
    geometry.Figures().Append(figure);
    return geometry;
}

void DrawEqCurve(UiState& s) {
    if (!s.page) return;
    auto graph = Named<muxc::Grid>(s.page, L"OvertoneEqGraph");
    if (!graph || graph.ActualWidth() <= 0) return;
    const auto eq = ot::extras::Eq();
    if (auto line = Named<muxs::Path>(s.page, L"OvertoneEqLine")) line.Data(EqCurve(eq, graph.ActualWidth(), false));
    if (auto fill = Named<muxs::Path>(s.page, L"OvertoneEqFill")) fill.Data(EqCurve(eq, graph.ActualWidth(), true));
}

std::wstring Decibels(double db) {
    wchar_t text[16];
    swprintf_s(text, std::abs(db - std::round(db)) < 0.05 ? L"%+.0f" : L"%+.1f", db);
    return std::abs(db) < 0.05 ? L"0" : text;
}

// Makes the Equalizer tab show what is on now. `presets`: also rebuild the user's own presets in the list.
void SyncEq(UiState& s, bool presets = false) try {
    if (!s.page) return;
    struct Quiet {  // no change events from what we set here, even if one of the calls throws
        bool& flag;
        bool before = std::exchange(flag, true);
        ~Quiet() { flag = before; }
    } quiet{s.syncing};
    const std::wstring tag = ot::extras::GenreEq() ? L"genre" : ot::extras::CustomEq().empty() ? L"off" : ot::extras::CustomEq();
    const bool ours = !ot::extras::CustomEq().empty();
    if (auto combo = Named<muxc::ComboBox>(s.page, L"OvertoneEq")) {
        auto items = combo.Items();
        if (presets) {
            while (items.Size() > kEqFixedItems) items.RemoveAtEnd();
            for (auto const& name : ot::extras::SavedEqs()) {
                muxc::ComboBoxItem item;
                item.Content(winrt::box_value(name));
                item.Tag(winrt::box_value(L"user:" + name));
                items.Append(item);
            }
        }
        for (uint32_t i = 0; i < items.Size(); ++i)
            if (auto item = items.GetAt(i).try_as<muxc::ComboBoxItem>();
                item && winrt::unbox_value_or<winrt::hstring>(item.Tag(), L"") == tag) { combo.SelectedIndex(int(i)); break; }
    }
    const auto eq = ot::extras::Eq();
    for (size_t i = 0; i < eq.size(); ++i) {
        if (auto band = Named<muxc::Slider>(s.page, (L"OvertoneEqBand" + std::to_wstring(i)).c_str())) band.Value(eq[i]);
        if (auto value = Named<muxc::TextBlock>(s.page, (L"OvertoneEqValue" + std::to_wstring(i)).c_str())) value.Text(Decibels(eq[i]));
    }
    DrawEqCurve(s);
    if (auto panel = Named<muxc::Grid>(s.page, L"OvertoneEqPanel")) panel.Opacity(ours && !ot::extras::EqBypass() ? 1.0 : 0.5);
    if (auto bypass = Named<muxcp::ToggleButton>(s.page, L"OvertoneEqBypass")) {
        bypass.IsEnabled(ours);
        bypass.IsChecked(ours && ot::extras::EqBypass());
    }
    if (auto remove = Named<muxc::Button>(s.page, L"OvertoneEqDelete")) remove.IsEnabled(tag.rfind(L"user:", 0) == 0);
    if (auto text = Named<muxc::TextBlock>(s.page, L"OvertoneEqPeak")) {
        const double peak = eq[0] + *std::max_element(eq.begin() + 1, eq.end());
        text.Text(!ours      ? std::wstring(L"The equalizer is off. Move a band to turn it on.")
                  : peak > 0 ? L"Loudest band: " + Decibels(peak) + L" dB. Loud songs may distort; Auto preamp makes room for the boost."
                             : L"Loudest band: " + Decibels(peak) + L" dB. No risk of distortion from the equalizer.");
    }
} catch (winrt::hresult_error const& e) {  // called from event handlers: an exception there would end Apple Music
    Write(L"equalizer page failed: 0x%08X %s", static_cast<unsigned>(e.code()), e.message().c_str());
}

void WireEq(const muxc::Grid& page) {
    if (auto combo = Named<muxc::ComboBox>(page, L"OvertoneEq"))
        combo.SelectionChanged([](wf::IInspectable const& sender, auto&&) {
            if (State().syncing) return;
            auto item = sender.as<muxc::ComboBox>().SelectedItem().try_as<muxc::ComboBoxItem>();
            const std::wstring tag(item ? winrt::unbox_value_or<winrt::hstring>(item.Tag(), L"") : winrt::hstring());
            if (tag == L"genre") ot::extras::SetGenreEq(true);
            else if (tag.empty() || tag == L"off") { ot::extras::SetGenreEq(false); ot::extras::SetCustomEq(L""); }
            else ot::extras::SetCustomEq(tag);
            SyncEq(State());
        });
    for (int i = 0; i <= 10; ++i) {
        auto band = Named<muxc::Slider>(page, (L"OvertoneEqBand" + std::to_wstring(i)).c_str());
        if (!band) continue;
        band.ValueChanged([i](auto&&, muxcp::RangeBaseValueChangedEventArgs const& e) {
            if (State().syncing) return;
            auto eq = ot::extras::Eq();
            eq[i] = e.NewValue();
            ot::extras::SetEq(eq);
            SyncEq(State());
        });
        // handled events too: the slider keeps its clicks to itself
        band.AddHandler(mux::UIElement::DoubleTappedEvent(), winrt::box_value(mux::Input::DoubleTappedEventHandler([](wf::IInspectable const& sender, auto&&) {
            if (auto slider = sender.try_as<muxc::Slider>()) slider.Value(0);
        })), true);
    }
    if (auto graph = Named<muxc::Grid>(page, L"OvertoneEqGraph"))
        graph.SizeChanged([](auto&&, auto&&) { try { DrawEqCurve(State()); } catch (...) {} });
    if (auto bypass = Named<muxcp::ToggleButton>(page, L"OvertoneEqBypass"))
        bypass.Click([](wf::IInspectable const& sender, auto&&) {
            ot::extras::SetEqBypass(winrt::unbox_value_or<bool>(sender.as<muxcp::ToggleButton>().IsChecked(), false));
            SyncEq(State());
        });
    if (auto automatic = Named<muxc::Button>(page, L"OvertoneEqAuto"))
        automatic.Click([](auto&&, auto&&) {
            auto eq = ot::extras::Eq();
            eq[0] = -(std::max)(0.0, *std::max_element(eq.begin() + 1, eq.end()));
            ot::extras::SetEq(eq);
            SyncEq(State());
        });
    if (auto reset = Named<muxc::Button>(page, L"OvertoneEqReset"))
        reset.Click([](auto&&, auto&&) { ot::extras::SetEq({}); SyncEq(State()); });
    if (auto save = Named<muxc::Button>(page, L"OvertoneEqSave"))
        save.Click([](auto&&, auto&&) {
            auto box = Named<muxc::TextBox>(State().page, L"OvertoneEqName");
            if (!box || !ot::extras::SaveEq(std::wstring(box.Text()))) return;
            box.Text(L"");
            SyncEq(State(), true);
        });
    if (auto remove = Named<muxc::Button>(page, L"OvertoneEqDelete"))
        remove.Click([](auto&&, auto&&) { ot::extras::DeleteEq(); SyncEq(State(), true); });
}

// Shows Apple's own settings in the quick toggles; they stay greyed out if Apple Music does not hand them over.
void SyncQuick(UiState& s) {
    for (auto const& q : kQuick) {
        auto toggle = Named<muxc::ToggleSwitch>(s.page, q.name);
        if (!toggle) continue;
        bool known = false;
        try {
            if (auto settings = AppleSettings()) {
                toggle.IsOn(q.get(settings));
                known = true;
            }
        } catch (...) {
        }
        toggle.IsEnabled(known);
        if (!known) Write(L"quick toggle: Apple Music did not give its '%s' setting", q.label);
    }
    amp::IPlaybackSettings playback{nullptr};
    try {
        if (auto settings = AppleSettings()) playback = settings.PlaybackSettings();
    } catch (...) {
    }
    auto read = [&](auto const& setting) {  // -1: not available
        try {
            return playback ? setting.get(playback) : -1;
        } catch (...) {
            return -1;
        }
    };
    for (auto const& a : kSliders)
        if (auto slider = Named<muxc::Slider>(s.page, a.name)) {
            const int value = read(a);
            const bool known = value >= a.low && value <= a.high;  // outside: another Apple Music version, leave it alone
            slider.IsEnabled(known);
            if (known) slider.Value(value);
            else Write(L"%s: unexpected value %d, switched off", a.name, value);
        }
    for (auto const& a : kChoices)
        if (auto combo = Named<muxc::ComboBox>(s.page, a.name)) {
            const int value = read(a);
            combo.IsEnabled(playback != nullptr);
            combo.SelectedIndex(value >= 1 && value <= 3 ? value - 1 : -1);
        }
}

// Hands a new value to Apple Music; `setting` is one of kSliders or kChoices.
template <typename T>
void SetApple(const T& setting, int value) {
    if (State().syncing) return;
    try {
        if (auto settings = AppleSettings()) setting.set(Need(settings.PlaybackSettings()), value);
        Write(L"%s: %d", setting.name, value);
    } catch (winrt::hresult_error const& e) {
        Write(L"%s failed: 0x%08X", setting.name, static_cast<unsigned>(e.code()));
    }
}

void WireQuick(const muxc::Grid& page) {
    for (auto const& a : kSliders)
        if (auto slider = Named<muxc::Slider>(page, a.name))
            slider.ValueChanged([&a](auto&&, muxcp::RangeBaseValueChangedEventArgs const& e) { SetApple(a, int(std::lround(e.NewValue()))); });
    for (auto const& a : kChoices)
        if (auto combo = Named<muxc::ComboBox>(page, a.name))
            combo.SelectionChanged([&a](wf::IInspectable const& sender, auto&&) {
                if (const int index = sender.as<muxc::ComboBox>().SelectedIndex(); index >= 0) SetApple(a, index + 1);
            });
    for (auto const& q : kQuick)
        if (auto toggle = Named<muxc::ToggleSwitch>(page, q.name))
            toggle.Toggled([&q](wf::IInspectable const& sender, auto&&) {
                auto& st = State();
                if (st.syncing) return;
                try {
                    const bool on = sender.as<muxc::ToggleSwitch>().IsOn();
                    if (auto settings = AppleSettings()) q.set(settings, on);
                    Write(L"quick toggle: %s %s", q.label, on ? L"on" : L"off");
                } catch (winrt::hresult_error const& e) {
                    Write(L"quick toggle '%s' failed: 0x%08X", q.label, static_cast<unsigned>(e.code()));
                }
            });
}

// Copies the font and position of Apple's own page title so ours sits exactly where "Home" does.
void MatchTitle(UiState& s) {
    if (!s.frame || !s.page) return;
    auto best = FindLargestNamed(s.frame, L"TitleTextBlock");
    if (!best || best.FontSize() < 20) return;
    if (auto title = Named<muxc::TextBlock>(s.page, L"OvertonePageTitle")) {
        title.FontSize(best.FontSize());
        title.FontWeight(best.FontWeight());
        title.FontFamily(best.FontFamily());
    }
    const auto p = Rel(best, s.frame);
    if (auto body = Named<muxc::StackPanel>(s.page, L"OvertonePageBody")) body.Padding({p.X, p.Y, p.X, 48});
}

void SetRowVisual(UiState& s);

void InjectPage(UiState& s) {
    if (s.page || !s.nav) return;
    auto frame = FindNamed(s.nav, L"ContentFrame").try_as<muxc::Frame>();
    if (!frame) return;
    auto host = muxm::VisualTreeHelper::GetParent(frame).try_as<muxc::Panel>();
    if (!host) return;
    auto page = Load<muxc::Grid>(PageXaml());
    if (auto folder = Named<muxc::Button>(page, L"OvertoneFolder"))
        folder.Click([](wf::IInspectable const&, mux::RoutedEventArgs const&) {
            ShellExecuteW(nullptr, L"open", (ot::core::DataDir() + L"\\themes").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        });
    if (auto folder = Named<muxc::Button>(page, L"OvertoneFolder2"))
        folder.Click([](wf::IInspectable const&, mux::RoutedEventArgs const&) {
            ShellExecuteW(nullptr, L"open", (ot::core::DataDir() + L"\\themes").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        });
    if (auto off = Named<muxc::Button>(page, L"OvertoneOff"))
        off.Click([](wf::IInspectable const&, mux::RoutedEventArgs const&) { ot::core::RequestDetach(); });
    if (auto tabs = Named<muxc::SelectorBar>(page, L"OvertoneTabs"))
        tabs.SelectionChanged([](muxc::SelectorBar const& bar, auto&&) {
            try {
                auto item = bar.SelectedItem();
                ShowTab(State(), item ? std::wstring(item.Name()) : L"OvertoneTabThemes");
            } catch (...) {
            }
        });
    // Playback controls; s.syncing suppresses the events fired while ShowPage mirrors the current state.
    auto tagOf = [](wf::IInspectable const& combo) {
        auto item = combo.as<muxc::ComboBox>().SelectedItem().try_as<muxc::ComboBoxItem>();
        return item ? std::wstring(winrt::unbox_value_or<winrt::hstring>(item.Tag(), L"")) : std::wstring();
    };
    if (auto smart = Named<muxc::ToggleSwitch>(page, L"OvertoneSmart"))
        smart.Toggled([](wf::IInspectable const& sender, auto&&) {
            auto& st = State();
            if (st.syncing) return;
            auto toggle = sender.as<muxc::ToggleSwitch>();
            ot::player::SetSmartShuffle(toggle.IsOn());
            if (toggle.IsOn() != ot::player::SmartShuffle()) {  // refused (e.g. no player yet): show the real state
                st.syncing = true;
                toggle.IsOn(ot::player::SmartShuffle());
                st.syncing = false;
            }
        });
    if (auto every = Named<muxc::ComboBox>(page, L"OvertoneEvery"))
        every.SelectionChanged([tagOf](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::player::SetSmartEvery(_wtoi(tagOf(sender).c_str()));
        });
    if (auto sleep = Named<muxc::ComboBox>(page, L"OvertoneSleep"))
        sleep.SelectionChanged([tagOf](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::player::SetSleepTimer(_wtoi(tagOf(sender).c_str()));
        });
    if (auto speed = Named<muxc::ComboBox>(page, L"OvertoneSpeed"))
        speed.SelectionChanged([tagOf](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::player::SetSpeed(_wtof(tagOf(sender).c_str()));
        });
    if (auto lyrics = Named<muxc::ToggleSwitch>(page, L"OvertoneLyrics"))
        lyrics.Toggled([](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::extras::SetFloatingLyrics(sender.as<muxc::ToggleSwitch>().IsOn());
        });
    if (auto window = Named<muxc::ToggleSwitch>(page, L"OvertoneVizWindow"))
        window.Toggled([](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::vizview::SetFloating(sender.as<muxc::ToggleSwitch>().IsOn());
        });
    if (auto style = Named<muxc::ComboBox>(page, L"OvertoneVizStyle"))
        style.SelectionChanged([tagOf](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::vizview::SetStyle(tagOf(sender));
        });
    if (auto colors = Named<muxc::ComboBox>(page, L"OvertoneVizColors"))
        colors.SelectionChanged([tagOf](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::vizview::SetColors(tagOf(sender));
        });
    if (auto art = Named<muxc::ToggleSwitch>(page, L"OvertoneArt"))
        art.Toggled([](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::song::SetMovingColors(sender.as<muxc::ToggleSwitch>().IsOn());
        });
    WireEq(page);
    WireQuick(page);
    if (auto discord = Named<muxc::ToggleSwitch>(page, L"OvertoneDiscord"))
        discord.Toggled([](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::extras::SetDiscord(sender.as<muxc::ToggleSwitch>().IsOn());
        });
    if (auto autoStart = Named<muxc::ToggleSwitch>(page, L"OvertoneAutoStart"))
        autoStart.Toggled([](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::core::SetAutoStart(sender.as<muxc::ToggleSwitch>().IsOn());
        });
    if (auto preview = Named<muxc::ToggleSwitch>(page, L"OvertonePreview"))
        preview.Toggled([](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::core::SetPreview(sender.as<muxc::ToggleSwitch>().IsOn());
        });
    muxc::Grid::SetRowSpan(page, 16);
    muxc::Grid::SetColumnSpan(page, 16);
    host.Children().Append(page);
    s.page = page;
    s.pageHost = host;
    s.frame = frame;
    // Any navigation in Apple Music closes our page.
    s.navigatedToken = frame.Navigated([](auto&&, auto&&) { try { HidePage(State()); } catch (...) {} });
    s.invokedToken = s.nav.ItemInvoked([](auto&&, auto&&) { try { HidePage(State()); } catch (...) {} });
    s.selectionToken = s.nav.SelectionChanged([](auto&&, auto&&) { try { HidePage(State()); } catch (...) {} });
    // Not every sidebar entry raises those (pinned playlists do not), so any click in the sidebar outside our own
    // row also closes the page, even when Apple already handled it.
    s.navTapped = winrt::box_value(mux::Input::TappedEventHandler([](wf::IInspectable const&, mux::Input::TappedRoutedEventArgs const& e) {
        try {
            auto& st = State();
            if (!st.pageOpen) return;
            for (auto at = e.OriginalSource().try_as<mux::DependencyObject>(); at; at = muxm::VisualTreeHelper::GetParent(at)) {
                if (st.row && at == st.row) return;
                // the player bar is inside the NavigationView too: skipping a song must not close the page
                if (auto part = at.try_as<mux::FrameworkElement>(); part && part.Name() == L"PaneContentGrid") return HidePage(st);
            }
        } catch (...) {
        }
    }));
    s.nav.AddHandler(mux::UIElement::TappedEvent(), s.navTapped, true);
    // And if Apple shows its own page again by itself, ours steps aside.
    s.frameVisibilityToken = frame.RegisterPropertyChangedCallback(mux::UIElement::VisibilityProperty(), [](auto&&, auto&&) {
        try {
            auto& st = State();
            if (st.pageOpen && st.frame && st.frame.Visibility() == mux::Visibility::Visible) HidePage(st);
        } catch (...) {
        }
    });
}

void ShowPage(UiState& s) {
    if (s.pageTimer) s.pageTimer.Stop();
    if (!s.page) InjectPage(s);
    if (!s.page || s.pageOpen) return;
    MatchTitle(s);  // before hiding the frame: it needs Apple's page laid out
    FillCards(s);
    s.syncing = true;  // mirror the player's current state without re-triggering it
    if (auto smart = Named<muxc::ToggleSwitch>(s.page, L"OvertoneSmart")) smart.IsOn(ot::player::SmartShuffle());
    auto pick = [&](const wchar_t* name, double value) {
        auto combo = Named<muxc::ComboBox>(s.page, name);
        if (!combo) return;
        int best = 0;
        double bestDiff = 1e9;
        for (uint32_t i = 0; i < combo.Items().Size(); ++i) {
            auto item = combo.Items().GetAt(i).try_as<muxc::ComboBoxItem>();
            const double diff = std::abs(_wtof(winrt::unbox_value_or<winrt::hstring>(item.Tag(), L"0").c_str()) - value);
            if (diff < bestDiff) { bestDiff = diff; best = int(i); }
        }
        combo.SelectedIndex(best);
    };
    pick(L"OvertoneSleep", ot::player::SleepMinutes());
    pick(L"OvertoneSpeed", ot::player::Speed());
    pick(L"OvertoneEvery", ot::player::SmartEvery());
    if (auto lyrics = Named<muxc::ToggleSwitch>(s.page, L"OvertoneLyrics")) lyrics.IsOn(ot::extras::FloatingLyrics());
    if (auto window = Named<muxc::ToggleSwitch>(s.page, L"OvertoneVizWindow")) window.IsOn(ot::vizview::Floating());
    auto pickTag = [&](const wchar_t* name, const std::wstring& tag) {
        if (auto combo = Named<muxc::ComboBox>(s.page, name))
            for (uint32_t i = 0; i < combo.Items().Size(); ++i)
                if (winrt::unbox_value_or<winrt::hstring>(combo.Items().GetAt(i).as<muxc::ComboBoxItem>().Tag(), L"") == tag) combo.SelectedIndex(int(i));
    };
    pickTag(L"OvertoneVizStyle", ot::vizview::Style());
    pickTag(L"OvertoneVizColors", ot::vizview::Colors());
    if (auto art = Named<muxc::ToggleSwitch>(s.page, L"OvertoneArt")) art.IsOn(ot::song::MovingColors());
    SyncEq(s, true);
    SyncQuick(s);
    if (auto discord = Named<muxc::ToggleSwitch>(s.page, L"OvertoneDiscord")) discord.IsOn(ot::extras::Discord());
    if (auto autoStart = Named<muxc::ToggleSwitch>(s.page, L"OvertoneAutoStart")) autoStart.IsOn(ot::core::AutoStart());
    if (auto preview = Named<muxc::ToggleSwitch>(s.page, L"OvertonePreview")) preview.IsOn(ot::core::Preview());
    s.syncing = false;
    s.frameLocal = s.frame.ReadLocalValue(mux::UIElement::VisibilityProperty());
    s.frame.Visibility(mux::Visibility::Collapsed);
    s.page.Visibility(mux::Visibility::Visible);
    if (auto selected = s.nav.SelectedItem())  // move the selection bar to our row while the page is open
        if (auto container = s.nav.ContainerFromMenuItem(selected))
            if (auto ind = FindNamed(container, L"SelectionIndicator")) {
                s.hiddenIndicator = ind;
                s.indicatorLocal = ind.ReadLocalValue(mux::UIElement::VisibilityProperty());
                ind.Visibility(mux::Visibility::Collapsed);
            }
    // and its highlight: show Apple's selected row as a normal one (visual state only; Apple's selection is untouched)
    if (auto selected = s.nav.SelectedItem())
        if (auto container = s.nav.ContainerFromMenuItem(selected))
            if (auto presenter = FindNamed(container, L"NavigationViewItemPresenter").try_as<muxc::Control>()) {
                mux::VisualStateManager::GoToState(presenter, L"Normal", false);
                s.unhighlighted = presenter;
                s.unhighlightedItem = container.try_as<muxc::NavigationViewItem>();
            }
    s.pageOpen = true;
    SetRowVisual(s);
    if (auto body = Named<mux::UIElement>(s.page, L"OvertonePageBody")) AnimateIn(body);
    Write(L"Themes page opened");
}

void HidePage(UiState& s) {
    if (!s.pageOpen) return;
    s.pageOpen = false;  // first: restoring the frame below calls back into here
    if (s.page) s.page.Visibility(mux::Visibility::Collapsed);
    if (s.frame) RestoreLocal(s.frame, mux::UIElement::VisibilityProperty(), s.frameLocal);
    if (s.hiddenIndicator) RestoreLocal(s.hiddenIndicator, mux::UIElement::VisibilityProperty(), s.indicatorLocal);
    s.hiddenIndicator = nullptr;
    // only if it is still Apple's selection (leaving by clicking another row has already moved it)
    if (s.unhighlighted && s.unhighlightedItem && s.unhighlightedItem.IsSelected())
        mux::VisualStateManager::GoToState(s.unhighlighted, L"Selected", false);
    s.unhighlighted = nullptr;
    s.unhighlightedItem = nullptr;
    s.frameLocal = s.indicatorLocal = nullptr;
    SetRowVisual(s);
    if (!s.pageTimer) {  // the page is about 1000 elements: free it when it stays closed
        s.pageTimer = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread().CreateTimer();
        s.pageTimer.IsRepeating(false);
        s.pageTimer.Interval(std::chrono::seconds(30));
        s.pageTimer.Tick([](auto&&, auto&&) {
            try {
                auto& st = State();
                if (!st.nav || !st.page || st.pageOpen) return;
                EjectPage(st);
                Write(L"Themes page freed");
            } catch (...) {
            }
        });
    }
    s.pageTimer.Start();
}

void EjectPage(UiState& s) {
    HidePage(s);
    if (s.pageTimer) s.pageTimer.Stop();
    if (s.frame && s.navigatedToken) s.frame.Navigated(s.navigatedToken);
    if (s.nav && s.invokedToken) s.nav.ItemInvoked(s.invokedToken);
    if (s.nav && s.selectionToken) s.nav.SelectionChanged(s.selectionToken);
    if (s.nav && s.navTapped) s.nav.RemoveHandler(mux::UIElement::TappedEvent(), s.navTapped);
    if (s.frame && s.frameVisibilityToken) s.frame.UnregisterPropertyChangedCallback(mux::UIElement::VisibilityProperty(), s.frameVisibilityToken);
    s.navTapped = nullptr;
    s.frameVisibilityToken = 0;
    if (s.page && s.pageHost) {
        uint32_t idx = 0;
        if (s.pageHost.Children().IndexOf(s.page, idx)) s.pageHost.Children().RemoveAt(idx);
    }
    s.page = nullptr;
    s.pageHost = nullptr;
    s.frame = nullptr;
    s.slots.clear();
    s.cardsSignature.clear();
    s.originalCard = nullptr;
    s.navigatedToken = s.invokedToken = s.selectionToken = {};
}

// ---------------------------------------------------------------- sidebar row

std::wstring RowXaml() {
    // Element names match Apple's rows (LayoutRoot, SelectionIndicator) so themes style ours the same way.
    return std::wstring(L"<Grid " OT_XMLNS L"x:Name=\"OvertoneRow\" Height=\"40\" VerticalAlignment=\"Top\" "
           L"HorizontalAlignment=\"Left\" Background=\"Transparent\" AutomationProperties.Name=\"Themes\">"
           L"<Grid x:Name=\"LayoutRoot\" Margin=\"4,2,4,2\" CornerRadius=\"4\" Background=\"Transparent\"/>"
           L"<Rectangle x:Name=\"SelectionIndicator\" Width=\"3\" Height=\"16\" RadiusX=\"1.5\" RadiusY=\"1.5\" "
           L"HorizontalAlignment=\"Left\" VerticalAlignment=\"Center\" Margin=\"4,0,0,0\" Opacity=\"0\">"
           L"<Rectangle.Style><Style TargetType=\"Rectangle\"><Setter Property=\"Fill\" Value=\"#FF0091FF\"/></Style></Rectangle.Style>"
           L"</Rectangle>"
           L"<Viewbox x:Name=\"OvertoneIconBox\" Width=\"20\" Height=\"20\" HorizontalAlignment=\"Left\" VerticalAlignment=\"Center\" Margin=\"14,0,0,0\">"
           L"<PathIcon x:Name=\"OvertoneIcon\" Data=\"") + kPaletteIcon + L"\"/></Viewbox>"
           L"<TextBlock x:Name=\"OvertoneLabel\" Text=\"Themes\" FontSize=\"14\" VerticalAlignment=\"Center\" Margin=\"48,0,0,0\"/>"
           L"</Grid>";
}

void SetRowVisual(UiState& s) {
    if (!s.rowPlate) return;
    const BYTE alpha = s.pageOpen ? 0x0F : s.pressed ? 0x0A : s.hover ? 0x0F : 0x00;
    s.rowPlate.Background(muxm::SolidColorBrush(Color{alpha, 255, 255, 255}));
    if (s.rowIndicator) s.rowIndicator.Opacity(s.pageOpen ? 1.0 : 0.0);
}

// Opens a gap under Apple's second row and lays our row into it, copying Apple's row geometry.
void PlaceRow(UiState& s) {
    if (!s.row || !s.menuRepeater) return;
    try {
        const double repeaterHeight = s.menuRepeater.ActualHeight();
        std::vector<std::pair<float, mux::FrameworkElement>> items;
        const int n = muxm::VisualTreeHelper::GetChildrenCount(s.menuRepeater);
        for (int i = 0; i < n; ++i) {
            auto fe = muxm::VisualTreeHelper::GetChild(s.menuRepeater, i).try_as<mux::FrameworkElement>();
            if (!fe || fe.Visibility() != mux::Visibility::Visible || fe.ActualHeight() <= 0) continue;
            const float y = Rel(fe, s.menuRepeater).Y;
            if (y < -1 || y > repeaterHeight + 1) continue;  // recycled rows are parked off-screen
            items.emplace_back(y, fe);
        }
        std::sort(items.begin(), items.end(), [](auto& a, auto& b) { return a.first < b.first; });
        if (items.size() < 2) return;
        const auto home = items[0].second;
        const auto after = items[1].second;

        if (s.gapItem != after) {
            if (s.gapItem) RestoreLocal(s.gapItem, mux::FrameworkElement::MarginProperty(), s.gapLocal);
            s.gapItem = after;
            s.gapOriginal = after.Margin();
            s.gapLocal = after.ReadLocalValue(mux::FrameworkElement::MarginProperty());
        }
        const double rowHeight = home.ActualHeight();
        auto gap = s.gapOriginal;
        gap.Bottom += rowHeight;
        if (!Same(after.Margin(), gap)) after.Margin(gap);

        const auto pos = Rel(after, s.menuRepeater);
        s.row.Height(rowHeight);
        if (std::isnan(s.row.Width()) || std::abs(s.row.Width() - after.ActualWidth()) > 0.5) s.row.Width(after.ActualWidth());
        const mux::Thickness rowMargin{pos.X, pos.Y + after.ActualHeight() + s.gapOriginal.Bottom, 0, 0};
        if (!Same(s.row.Margin(), rowMargin)) s.row.Margin(rowMargin);

        if (auto plate = FindNamed(home, L"LayoutRoot"); plate && plate.ActualWidth() > 0) {
            const auto p = Rel(plate, home);
            s.rowPlate.Margin({p.X, p.Y, home.ActualWidth() - p.X - plate.ActualWidth(), rowHeight - p.Y - plate.ActualHeight()});
            if (auto g = plate.try_as<muxc::Grid>()) s.rowPlate.CornerRadius(g.CornerRadius());
        }
        if (auto icon = FindNamed(home, L"IconBox"); icon && icon.ActualHeight() > 0) {
            const auto p = Rel(icon, home);
            s.rowIconBox.Width(icon.ActualHeight());
            s.rowIconBox.Height(icon.ActualHeight());
            s.rowIconBox.Margin({p.X, 0, 0, 0});
        }
        // The label lives in the presenter named "ContentPresenter"; the icon's glyph is also a TextBlock,
        // so search only inside the label's presenter.
        if (auto host = FindNamed(home, L"ContentPresenter"))
            if (auto label = FindLabel(host)) {
                const auto p = Rel(label, home);
                s.rowLabel.Margin({p.X, 0, 0, 0});
                s.rowLabel.FontSize(label.FontSize());
                s.rowLabel.FontFamily(label.FontFamily());
                s.rowLabel.FontWeight(label.FontWeight());
            }
        if (auto ind = FindNamed(home, L"SelectionIndicator").try_as<muxs::Rectangle>()) {
            const auto p = Rel(ind, home);
            s.rowIndicator.Width(ind.ActualWidth());
            s.rowIndicator.Height(ind.ActualHeight());
            s.rowIndicator.Margin({p.X, 0, 0, 0});
            s.rowIndicator.RadiusX(ind.RadiusX());
            s.rowIndicator.RadiusY(ind.RadiusY());
            // Adopt Apple's own accent brush, but only while no theme has overridden it.
            if (!s.indicatorStyled && ind.ReadLocalValue(muxs::Shape::FillProperty()) == mux::DependencyProperty::UnsetValue() && ind.Fill()) {
                mux::Style style{winrt::xaml_typename<muxs::Rectangle>()};
                style.Setters().Append(mux::Setter(muxs::Shape::FillProperty(), ind.Fill()));
                s.rowIndicator.Style(style);
                s.indicatorStyled = true;
            }
        }
    } catch (winrt::hresult_error const& e) {
        Write(L"placing Themes row failed: 0x%08X %s", static_cast<unsigned>(e.code()), e.message().c_str());
    } catch (...) {
    }
}

void InjectRow(UiState& s) {
    if (s.row || !s.nav) return;
    auto scroller = FindNamed(s.nav, L"MenuItemsScrollViewer").try_as<muxc::ScrollViewer>();
    auto repeater = FindNamed(s.nav, L"MenuItemsHost").try_as<muxc::ItemsRepeater>();
    if (!scroller || !repeater || scroller.Content() != repeater) return;  // template not ready; retried later

    auto row = Load<muxc::Grid>(RowXaml());
    s.rowPlate = Named<muxc::Grid>(row, L"LayoutRoot");
    s.rowIndicator = Named<muxs::Rectangle>(row, L"SelectionIndicator");
    s.rowIconBox = Named<muxc::Viewbox>(row, L"OvertoneIconBox");
    s.rowIcon = Named<muxc::PathIcon>(row, L"OvertoneIcon");
    s.rowLabel = Named<muxc::TextBlock>(row, L"OvertoneLabel");
    auto hover = [](bool on) {
        return [on](auto&&, auto&&) {
            try {
                auto& st = State();
                st.hover = on;
                if (!on) st.pressed = false;
                SetRowVisual(st);
            } catch (...) {
            }
        };
    };
    row.PointerEntered(hover(true));
    row.PointerExited(hover(false));
    row.PointerCanceled(hover(false));
    row.PointerPressed([](auto&&, auto&&) { try { auto& st = State(); st.pressed = true; SetRowVisual(st); } catch (...) {} });
    row.PointerReleased([](auto&&, auto&&) { try { auto& st = State(); st.pressed = false; SetRowVisual(st); } catch (...) {} });
    row.Tapped([](auto&&, auto&&) { try { ShowPage(State()); } catch (...) {} });

    muxc::Grid host;
    scroller.Content(nullptr);
    host.Children().Append(repeater);
    host.Children().Append(row);
    scroller.Content(host);

    s.row = row;
    s.menuScroller = scroller;
    s.menuRepeater = repeater;
    s.menuHost = host;
    s.repeaterSizeToken = repeater.SizeChanged([](auto&&, auto&&) { PlaceRow(State()); });
    row.SizeChanged([](auto&&, auto&&) { PlaceRow(State()); });
    Write(L"Themes row added to the sidebar");
}

void EjectRow(UiState& s) {
    if (s.menuRepeater && s.repeaterSizeToken) s.menuRepeater.SizeChanged(s.repeaterSizeToken);
    if (s.gapItem) RestoreLocal(s.gapItem, mux::FrameworkElement::MarginProperty(), s.gapLocal);
    if (s.menuScroller && s.menuHost && s.menuRepeater) {
        s.menuScroller.Content(nullptr);
        s.menuHost.Children().Clear();
        s.menuScroller.Content(s.menuRepeater);  // exactly as Apple had it
    }
    if (s.row) Write(L"Themes row removed");
    s.row = s.rowPlate = nullptr;
    s.rowIndicator = nullptr;
    s.rowIconBox = nullptr;
    s.rowIcon = nullptr;
    s.rowLabel = nullptr;
    s.menuScroller = nullptr;
    s.menuRepeater = nullptr;
    s.menuHost = nullptr;
    s.gapItem = nullptr;
    s.gapLocal = nullptr;
    s.repeaterSizeToken = {};
    s.hover = s.pressed = s.indicatorStyled = false;
}

// ---------------------------------------------------------------- artwork()

constexpr Color kNightTint{255, 0x14, 0x18, 0x22};  // song-tinted glass before a cover is known

// Apple's artwork addresses (amp-artwork-id://...) only load through Apple's own image loader, so reuse the
// cover Apple already shows in the player bar: Image #StaticArtwork inside the now-playing display (#LCD).
muxc::Image LcdArtwork(UiState& s) {
    if (!s.nav || !s.nav.XamlRoot()) return nullptr;
    auto lcd = FindNamed(s.nav.XamlRoot().Content(), L"LCD");
    return lcd ? FindNamed(lcd, L"StaticArtwork").try_as<muxc::Image>() : nullptr;
}

// Average colour of the cover, darkened, as the glass tint.
winrt::fire_and_forget SampleTint(muxc::Image cover) {
    try {
        muxm::Imaging::RenderTargetBitmap bitmap;
        co_await bitmap.RenderAsync(cover, 16, 16);
        auto pixels = co_await bitmap.GetPixelsAsync();  // BGRA
        const uint8_t* p = pixels.data();
        uint64_t r = 0, g = 0, b = 0, n = 0;
        for (uint32_t i = 0; i + 3 < pixels.Length(); i += 4, ++n) { b += p[i]; g += p[i + 1]; r += p[i + 2]; }
        if (!n) co_return;
        const Color tint{255, BYTE(r / n * 4 / 10), BYTE(g / n * 4 / 10), BYTE(b / n * 4 / 10)};
        for (auto& t : State().artTints) {
            t.TintColor(tint);
            t.FallbackColor(tint);
        }
    } catch (...) {
    }
}

void RefreshArtwork(UiState& s, bool force) {
    const std::wstring key = ot::player::ArtworkUri();  // changes with the song
    if (force || key != s.artUri) {
        s.artUri = key;
        s.sampleCountdown = 4;  // the new cover loads asynchronously: re-sample for a few ticks
    }
    if (s.sampleCountdown <= 0) return;
    --s.sampleCountdown;
    auto cover = LcdArtwork(s);
    // A 1200 px cover from Apple's loader for the backdrop; the player bar's thumbnail if that fails.
    muxm::ImageSource source = s.artBrushes.empty() ? nullptr : ot::player::LargeArtwork(1200);
    if (!source && cover) source = cover.Source();
    if (source && s.sampleCountdown == 3) {  // once per song: which source the backdrop got
        auto bitmap = source.try_as<muxm::Imaging::BitmapImage>();
        Write(L"artwork backdrop: %s %d px", winrt::get_class_name(source).c_str(), bitmap ? bitmap.PixelWidth() : -1);
    }
    for (auto& b : s.artBrushes) b.ImageSource(source);
    if (cover && source && !s.artTints.empty()) {
        SampleTint(cover);
    } else {  // no cover: the dark night blue, never WinUI's default white tint
        for (auto& t : s.artTints) {
            t.TintColor(kNightTint);
            t.FallbackColor(kNightTint);
        }
    }
}

void EnsureArtTimer(UiState& s) {
    if (!s.artTimer) {  // shortcut: polls once a second instead of a now-playing event; cheap and robust
        s.artTimer = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread().CreateTimer();
        s.artTimer.Interval(std::chrono::seconds(1));
        s.artTimer.Tick([](auto&&, auto&&) { try { RefreshArtwork(State(), false); } catch (...) {} });
    }
    s.artTimer.Start();
}

std::vector<std::wstring> FunctionArgs(const std::wstring& expr) {
    const size_t open = expr.find(L'('), close = expr.rfind(L')');
    if (open == std::wstring::npos || close == std::wstring::npos || close < open) return {};
    return SplitArgs(std::wstring_view(expr).substr(open + 1, close - open - 1));
}

// artwork(opacity): the current song's cover; opacity < 1 lets the window behind show under it.
muxm::ImageBrush MakeArtworkBrush(UiState& s, const std::wstring& expr) {
    const auto args = FunctionArgs(expr);
    muxm::ImageBrush brush;
    brush.Stretch(muxm::Stretch::UniformToFill);
    brush.Opacity(Num(args.empty() ? L"" : args[0], 1.0));
    s.artBrushes.push_back(brush);
    EnsureArtTimer(s);
    RefreshArtwork(s, true);
    return brush;
}

// acrylic(artwork, tintOpacity, luminosityOpacity): frosted glass tinted by the playing song.
muxm::AcrylicBrush MakeArtworkAcrylic(UiState& s, const std::wstring& expr) {
    const auto args = FunctionArgs(expr);
    muxm::AcrylicBrush brush;
    brush.TintColor(kNightTint);
    brush.FallbackColor(kNightTint);
    brush.TintOpacity(Num(args.size() > 1 ? args[1] : L"", 0.72));
    brush.TintLuminosityOpacity(winrt::box_value(Num(args.size() > 2 ? args[2] : L"", 0.8)).as<wf::IReference<double>>());
    s.artTints.push_back(brush);
    EnsureArtTimer(s);
    RefreshArtwork(s, true);
    return brush;
}

void StopArtwork(UiState& s) {  // on detach or a theme change, when the engine also drops its cached values
    if (s.artTimer) s.artTimer.Stop();
    s.artBrushes.clear();
    s.artTints.clear();
    s.artUri.clear();
}

bool IsArtworkValue(const std::wstring& value) {
    const std::wstring v = Lower(Trim(value));
    return v.rfind(L"artwork(", 0) == 0 || v.rfind(L"acrylic(artwork", 0) == 0;
}

bool UsesArtwork(const ot::Theme& theme) {
    for (auto& rule : theme.rules)
        for (auto& d : rule.decls)
            if (IsArtworkValue(d.value)) return true;
    return false;
}

// WinUI's shared accent brushes (switches, checked toggle buttons, progress bars, links, focus): recoloured in
// place, so every control drawing with them follows the theme's @accent at once, whatever visual state it is in.
// Each one's own colour is kept to put back. Never destroyed: they are Apple Music's XAML objects.
std::vector<std::pair<muxm::SolidColorBrush, Color>>& AccentOriginals() {
    static auto& saved = *new std::vector<std::pair<muxm::SolidColorBrush, Color>>();
    return saved;
}

void TintAccent(const ot::Theme& theme) {
    static const wchar_t* const kKeys[] = {
        L"AccentFillColorDefaultBrush", L"AccentFillColorSecondaryBrush", L"AccentFillColorTertiaryBrush",
        L"AccentTextFillColorPrimaryBrush", L"AccentTextFillColorSecondaryBrush", L"AccentTextFillColorTertiaryBrush",
        L"AccentFillColorSelectedTextBackgroundBrush", L"SystemControlHighlightAccentBrush",
        L"SystemControlForegroundAccentBrush", L"SystemControlBackgroundAccentBrush", L"SystemControlHighlightAltAccentBrush",
        // checkboxes (the AirPlay speaker list) draw with their own copies
        L"CheckBoxCheckBackgroundFillChecked", L"CheckBoxCheckBackgroundFillCheckedPointerOver",
        L"CheckBoxCheckBackgroundFillCheckedPressed", L"CheckBoxCheckBackgroundStrokeChecked",
        L"CheckBoxCheckBackgroundStrokeCheckedPointerOver", L"CheckBoxCheckBackgroundStrokeCheckedPressed"};
    Color accent{};
    const bool want = ParseColor(theme.Var(L"accent"), accent);  // a plain colour only; gradients keep Windows' accent
    auto& saved = AccentOriginals();
    if (saved.empty() && want) {
        auto resources = mux::Application::Current().Resources();
        for (auto key : kKeys) {
            try {
                auto brush = resources.Lookup(winrt::box_value(winrt::hstring(key))).try_as<muxm::SolidColorBrush>();
                const bool seen = brush && std::any_of(saved.begin(), saved.end(), [&](auto& e) { return e.first == brush; });
                if (brush && !seen) saved.emplace_back(brush, brush.Color());
            } catch (...) {  // not defined in this Apple Music
            }
        }
        Write(L"accent: %zu shared brush(es)", saved.size());
    }
    for (auto& [brush, original] : saved) {
        try {
            Color c = want ? accent : original;
            c.A = original.A;
            brush.Color(c);
        } catch (...) {
        }
    }
}

void TintRowIcon(UiState& s, const ot::Theme& theme) {
    if (!s.rowIcon) return;
    Color c{};
    if (ParseColor(theme.Var(L"icon"), c)) s.rowIcon.Foreground(muxm::SolidColorBrush(c));
    else s.rowIcon.ClearValue(muxc::IconElement::ForegroundProperty());
}

}  // namespace

// ---------------------------------------------------------------- ot::ui

namespace ot::ui {

void SongChanged() {
    try {
        auto& s = State();
        if (s.artTimer && s.artTimer.IsRunning() && ot::player::ArtworkUri() != s.artUri) RefreshArtwork(s, false);
    } catch (...) {
    }
}

bool IsFunctionValue(const std::wstring& value) {
    std::wstring v = Lower(Trim(value));
    return v.rfind(L"acrylic(", 0) == 0 || v.rfind(L"linear(", 0) == 0 || v.rfind(L"radial(", 0) == 0 ||
           v.rfind(L"mesh(", 0) == 0 || v.rfind(L"artwork(", 0) == 0;
}

bool MakeFunctionValue(const std::wstring& expr, InstanceHandle& out, ::IInspectable** keepAlive) {
    *keepAlive = nullptr;
    try {
        const std::wstring v = Lower(Trim(expr));
        muxm::Brush brush = v.rfind(L"artwork(", 0) == 0           ? muxm::Brush(MakeArtworkBrush(State(), expr))
                            : v.rfind(L"acrylic(artwork", 0) == 0  ? muxm::Brush(MakeArtworkAcrylic(State(), expr))
                                                                    : BrushFrom(expr);
        if (!brush) return false;
        out = Register(brush);
        if (!out) return false;
        *keepAlive = static_cast<::IInspectable*>(winrt::detach_abi(brush));
        return true;
    } catch (winrt::hresult_error const& e) {
        Write(L"value '%s' failed: 0x%08X %s", expr.c_str(), static_cast<unsigned>(e.code()), e.message().c_str());
    } catch (...) {
    }
    return false;
}

bool OnElement(InstanceHandle h, const std::wstring& type, const std::wstring& name) {
    try {
        auto& s = State();
        if (type == L"Microsoft.UI.Xaml.Controls.NavigationView" && name == L"NavView") {
            if (s.navHandle == h && s.nav) return false;
            s.nav = FromHandle(h).try_as<muxc::NavigationView>();
            s.navHandle = s.nav ? h : 0;
            return s.nav != nullptr;
        }
        if (name == L"MenuItemsHost" || name == L"ContentFrame") return s.nav && !s.row;  // late template parts
        if (type.size() >= 23 && type.compare(type.size() - 23, 23, L"DesktopWindowXamlSource") == 0) {
            for (auto& x : s.sources)
                if (x.handle == h) return false;
            XamlSource x;
            x.handle = h;
            x.src = FromHandle(h).try_as<mux::Hosting::DesktopWindowXamlSource>();
            if (!x.src) return false;
            try {
                // A window still being set up has no site bridge yet. Calling through a null WinRT object is a
                // crash, not an exception, so check before every step.
                if (auto bridge = x.src.SiteBridge()) x.window = GetAncestor(reinterpret_cast<HWND>(bridge.WindowId().Value), GA_ROOT);
            } catch (...) {
            }
            if (!x.window) {
                Write(L"backdrop: a window without a handle is left alone");
                return false;
            }
            // let go of windows that have closed, or they would stay in memory until the next theme change
            s.sources.erase(std::remove_if(s.sources.begin(), s.sources.end(), [](auto& old) { return !IsWindow(old.window); }), s.sources.end());
            s.sources.push_back(std::move(x));
            return true;
        }
    } catch (...) {
    }
    return false;
}

bool LostItsRow(IInspectable* element) {
    try {
        wf::IInspectable o{nullptr};
        winrt::copy_from_abi(o, element);
        if (!o.try_as<muxcp::ListViewItemPresenter>() && !o.try_as<muxcp::GridViewItemPresenter>()) return false;
        return !muxm::VisualTreeHelper::GetParent(o.as<mux::DependencyObject>());
    } catch (...) {
        return true;
    }
}

void OnElementRemoved(InstanceHandle h) {
    UiState* state = nullptr;
    {
        std::lock_guard g(g_statesLock);
        auto it = g_states.find(GetCurrentThreadId());
        if (it == g_states.end()) return;
        state = it->second;  // never freed, so safe to use after unlocking (EjectPage's handlers call State())
    }
    UiState& s = *state;
    if (h == s.navHandle) {
        // The sidebar went away, normally because Apple Music is closing. Only forget our pieces: editing a UI that
        // is being torn down hung Apple Music's shutdown.
        if (s.artTimer) s.artTimer.Stop();  // nothing left to refresh
        if (s.pageTimer) s.pageTimer.Stop();
        s.nav = nullptr;
        s.navHandle = 0;
        s.row = s.rowPlate = nullptr;
        s.rowIndicator = nullptr;
        s.rowIconBox = nullptr;
        s.rowIcon = nullptr;
        s.rowLabel = nullptr;
        s.menuScroller = nullptr;
        s.menuRepeater = nullptr;
        s.menuHost = nullptr;
        s.gapItem = nullptr;
        s.gapLocal = nullptr;
        s.repeaterSizeToken = {};
        s.page = nullptr;
        s.pageHost = nullptr;
        s.frame = nullptr;
        s.slots.clear();
        s.cardsSignature.clear();
        s.originalCard = nullptr;
        s.frameLocal = s.indicatorLocal = nullptr;
        s.hiddenIndicator = nullptr;
        s.unhighlighted = nullptr;
        s.unhighlightedItem = nullptr;
        s.navigatedToken = s.invokedToken = s.selectionToken = {};
        s.navTapped = nullptr;
        s.frameVisibilityToken = 0;
        s.pageOpen = false;
    }
    s.sources.erase(std::remove_if(s.sources.begin(), s.sources.end(), [h](auto& x) { return x.handle == h; }),
                    s.sources.end());
}

// ---- Preview mode: fake the sidebar playlist names so screenshots leak nothing ----

constexpr const wchar_t* kDummyPlaylists[] = {
    L"Late Night Drive", L"Gym Session", L"Focus Flow", L"Throwback Mix", L"Summer Nights",
    L"Coding Beats", L"Rainy Day", L"Party Starters", L"Acoustic Mornings", L"Deep Cuts",
};
constexpr int kDummyCount = 10;

// True when a sidebar item's data is a playlist (not Home, Radio, Library...).
bool IsPlaylistItem(const mux::FrameworkElement& item) {
    try {
        if (auto dc = item.DataContext())
            if (auto driven = dc.try_as<winrt::AMP::Services::CommonModels::IContentDescriptorDriven>())
                if (auto d = driven.ContentDescriptor()) return d.IsPlaylist();
    } catch (...) {
    }
    return false;
}

// Renames the real sidebar playlists to stable dummy names (by position) while Preview mode is on.
void RenamePlaylists(UiState& s) {
    if (!s.menuRepeater) return;
    int idx = 0;
    const int n = muxm::VisualTreeHelper::GetChildrenCount(s.menuRepeater);
    for (int i = 0; i < n; ++i) {
        auto item = muxm::VisualTreeHelper::GetChild(s.menuRepeater, i).try_as<mux::FrameworkElement>();
        if (!item || !IsPlaylistItem(item)) continue;
        auto host = FindNamed(item, L"ContentPresenter");
        auto label = host ? FindLabel(host) : nullptr;
        if (!label) continue;
        const winrt::hstring dummy{kDummyPlaylists[idx++ % kDummyCount]};
        if (label.Text() == dummy) continue;  // already faked
        bool known = false;
        for (auto& [lbl, orig] : s.previewNames)
            if (lbl == label) { known = true; break; }
        if (!known) s.previewNames.emplace_back(label, label.Text());  // remember the real name once
        label.Text(dummy);
    }
}

void RestorePlaylists(UiState& s) {
    for (auto& [label, original] : s.previewNames)
        try { if (label) label.Text(original); } catch (...) {}
    s.previewNames.clear();
}

// Starts or stops the faking timer to match Preview mode. Called from ApplyTheme (SetPreview triggers a reload).
void UpdatePreview(UiState& s) {
    if (ot::core::Preview() && s.menuRepeater) {
        RenamePlaylists(s);
        if (!s.previewTimer) {
            s.previewTimer = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread().CreateTimer();
            s.previewTimer.Interval(std::chrono::milliseconds(500));  // re-apply as rows refresh or scroll
            s.previewTimer.Tick([](auto&&, auto&&) { try { RenamePlaylists(State()); } catch (...) {} });
        }
        s.previewTimer.Start();
    } else {
        if (s.previewTimer) s.previewTimer.Stop();
        RestorePlaylists(s);
    }
}

void ApplyTheme(const Theme& theme) {
    auto& s = State();
    try {
        InjectRow(s);
        TintRowIcon(s, theme);
        TintAccent(theme);
        // the floating lyrics window wears the sidebar's colours (none: Apple Music's own look, plain frosted glass)
        ot::extras::SetLyricsLook(theme.Var(L"pane").empty() && theme.Var(L"bg").empty() ? nullptr : VarBrush(theme, {L"pane", L"bg"}, L"#FF262626"),
                                  theme.Var(L"text").empty() ? nullptr : VarBrush(theme, {L"text"}, L"#FFFFFFFF"));
        Color accent{255, 250, 45, 72};
        ParseColor(theme.Var(L"accent"), accent);
        ot::vizview::SetTheme(accent, theme.Var(L"pane").empty() && theme.Var(L"bg").empty() ? nullptr : VarBrush(theme, {L"pane", L"bg"}, L"#FF262626"));
        Color second = accent;
        ParseColor(theme.Var(L"icon"), second);
        ot::song::SetTheme(accent, second);
        PlaceRow(s);
        if (s.pageOpen) FillCards(s);
        if (s.nav) ot::player::Attach(s.nav, theme.Var(L"accent"));
        if (s.artTimer) {
            if (UsesArtwork(theme)) {
                s.artTimer.Start();
                RefreshArtwork(s, true);
            } else {
                s.artTimer.Stop();
            }
        }
        UpdatePreview(s);  // fake or restore the sidebar playlist names (Preview mode)
    } catch (winrt::hresult_error const& e) {
        Write(L"Themes row/page failed: 0x%08X %s", static_cast<unsigned>(e.code()), e.message().c_str());
    } catch (...) {
    }
    ApplyBackdrop(s, Lower(Trim(theme.Var(L"backdrop"))));
}

void OpenThemesPage() {
    try {
        auto& s = State();
        if (s.nav) ShowPage(s);
    } catch (winrt::hresult_error const& e) {
        Write(L"opening Themes page failed: 0x%08X %s", static_cast<unsigned>(e.code()), e.message().c_str());
    } catch (...) {
    }
}

void StopArtwork() { ::StopArtwork(State()); }

void Eject() {
    auto& s = State();
    ot::player::Detach();
    if (s.previewTimer) s.previewTimer.Stop();
    RestorePlaylists(s);  // put the real playlist names back if Preview mode was on
    StopArtwork(s);
    try { EjectPage(s); } catch (...) {}
    try { EjectRow(s); } catch (...) {}
    TintAccent(ot::Theme{});  // Windows' own accent back
    ApplyBackdrop(s, L"");
    s.nav = nullptr;
    s.navHandle = 0;
    s.sources.clear();
}

// Dump annotation: text/glyph, then on-screen bounds and background, e.g.  "Home"  @64,120 180x40 bg=#FF1C1C1E
std::wstring Describe(InstanceHandle h, const std::wstring& type) {
    try {
        auto obj = FromHandle(h);
        if (!obj) return L"";
        std::wstring out;
        wchar_t buf[96];
        if (type == L"Microsoft.UI.Xaml.Controls.TextBlock") {
            std::wstring t(obj.as<muxc::TextBlock>().Text());
            if (t.size() > 60) t = t.substr(0, 57) + L"...";
            if (!t.empty()) out += L"\"" + t + L"\"";
        } else if (type == L"Microsoft.UI.Xaml.Controls.FontIcon") {
            std::wstring g(obj.as<muxc::FontIcon>().Glyph());
            if (!g.empty()) { swprintf_s(buf, L"U+%04X", static_cast<unsigned>(g[0])); out += buf; }
        }
        auto fe = obj.try_as<mux::FrameworkElement>();
        if (!fe) return out;
        const double w = fe.ActualWidth(), ht = fe.ActualHeight();
        if (w > 0 && ht > 0) {
            const auto p = fe.TransformToVisual(mux::UIElement{nullptr}).TransformPoint({0, 0});
            swprintf_s(buf, L" @%.0f,%.0f %.0fx%.0f", p.X, p.Y, w, ht);
            out += buf;
        }
        muxm::Brush bg{nullptr};
        if (auto panel = fe.try_as<muxc::Panel>()) bg = panel.Background();
        else if (auto border = fe.try_as<muxc::Border>()) bg = border.Background();
        else if (auto control = fe.try_as<muxc::Control>()) bg = control.Background();
        else if (auto presenter = fe.try_as<muxc::ContentPresenter>()) bg = presenter.Background();
        else if (auto shape = fe.try_as<muxs::Shape>()) bg = shape.Fill();
        if (bg) out += L" bg=" + BrushText(bg);
        // Borders draw lines that are easy to mistake for something else; show them too.
        mux::Thickness bt{};
        muxm::Brush bb{nullptr};
        if (auto grid = fe.try_as<muxc::Grid>()) bt = grid.BorderThickness(), bb = grid.BorderBrush();
        else if (auto border = fe.try_as<muxc::Border>()) bt = border.BorderThickness(), bb = border.BorderBrush();
        else if (auto control = fe.try_as<muxc::Control>()) bt = control.BorderThickness(), bb = control.BorderBrush();
        if (bb && (bt.Left > 0 || bt.Top > 0 || bt.Right > 0 || bt.Bottom > 0)) {
            swprintf_s(buf, L" border=%g,%g,%g,%g ", bt.Left, bt.Top, bt.Right, bt.Bottom);
            out += buf + BrushText(bb);
        }
        if (fe.Opacity() < 1.0) { swprintf_s(buf, L" opacity=%.2f", fe.Opacity()); out += buf; }
        // the data behind an element, where it starts (not repeated on every child that inherits it)
        auto parent = muxm::VisualTreeHelper::GetParent(fe).try_as<mux::FrameworkElement>();
        if (auto dc = fe.DataContext(); dc && (!parent || parent.DataContext() != dc)) {
            out += L" dc=" + std::wstring(winrt::get_class_name(dc));
            if (auto driven = dc.try_as<winrt::AMP::Services::CommonModels::IContentDescriptorDriven>())
                if (auto d = driven.ContentDescriptor())
                    out += L" desc=" + std::wstring(winrt::AMP::Services::CommonModels::ContentDescriptor::SerializeContentDescriptors(
                                           winrt::single_threaded_vector<winrt::AMP::Services::CommonModels::ContentDescriptor>({d}).GetView()));
            if (auto items = fe.try_as<muxc::ItemsControl>(); items && items.ItemsSource())
                out += L" source=" + std::wstring(winrt::get_class_name(items.ItemsSource()));
        }
        return out;
    } catch (...) {
    }
    return L"";
}

}  // namespace ot::ui
