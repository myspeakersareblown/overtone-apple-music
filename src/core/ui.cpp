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

namespace wf = winrt::Windows::Foundation;
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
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

muxm::Brush BrushFrom(const std::wstring& raw) {
    const std::wstring expr = Trim(raw);
    Color c{};
    if (ParseColor(expr, c)) return muxm::SolidColorBrush(c);
    const size_t open = expr.find(L'('), close = expr.rfind(L')');
    if (open == std::wstring::npos || close == std::wstring::npos || close < open) return nullptr;
    const std::wstring fn = Lower(Trim(std::wstring_view(expr).substr(0, open)));
    const auto args = SplitArgs(std::wstring_view(expr).substr(open + 1, close - open - 1));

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
bool IsLyricsWindow(HWND window) {
    wchar_t title[32] = L"";
    GetWindowTextW(window, title, 32);
    return wcscmp(title, L"Overtone lyrics") == 0;
}

void ApplyBackdrop(UiState& s, const std::wstring& want) {
    // Touching the XAML host of a window that has closed (the equalizer, the lyrics window) crashes Apple Music
    // outright, with no error to catch: drop closed windows before anything else.
    s.sources.erase(std::remove_if(s.sources.begin(), s.sources.end(), [](auto& x) { return !x.window || !IsWindow(x.window); }),
                    s.sources.end());
    for (auto& x : s.sources) {
        try {
            if (x.applied == want) continue;
            if (IsLyricsWindow(x.window)) continue;  // Overtone's own floating lyrics window keeps its own backdrop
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

std::wstring PageXaml() {
    return std::wstring(L"<Grid " OT_XMLNS L"x:Name=\"OvertonePage\" Background=\"Transparent\" Visibility=\"Collapsed\">"
           L"<ScrollViewer x:Name=\"OvertonePageScroll\" HorizontalScrollMode=\"Disabled\" VerticalScrollBarVisibility=\"Auto\">"
           L"<StackPanel x:Name=\"OvertonePageBody\" Padding=\"40,97,40,48\">"
           L"<TextBlock x:Name=\"OvertonePageTitle\" Text=\"Themes\" FontSize=\"34\" FontWeight=\"Bold\"/>"
           L"<SelectorBar x:Name=\"OvertoneTabs\" Margin=\"-12,10,0,22\">"
           // own labels: the built-in one picks up Apple's icon font
           L"<SelectorBarItem x:Name=\"OvertoneTabThemes\" IsSelected=\"True\"><SelectorBarItem.Child>"
           L"<TextBlock Text=\"Themes\" FontFamily=\"Segoe UI Variable Text\" FontSize=\"14\" Margin=\"12,6\"/></SelectorBarItem.Child></SelectorBarItem>"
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
           L"<ComboBox x:Name=\"OvertoneEq\" Header=\"Equalizer\" MinWidth=\"260\" Margin=\"0,12,0,0\">"
           L"<ComboBoxItem Content=\"Off\" Tag=\"off\"/>"
           L"<ComboBoxItem Content=\"Match the song's genre\" Tag=\"genre\"/>"
           L"<ComboBoxItem Content=\"Super Bass\" Tag=\"superbass\"/>"
           L"<ComboBoxItem Content=\"V-Shape\" Tag=\"vshape\"/>"
           L"<ComboBoxItem Content=\"Warm\" Tag=\"warm\"/>"
           L"<ComboBoxItem Content=\"Vocal Boost\" Tag=\"vocal\"/></ComboBox>"
           L"<ToggleSwitch x:Name=\"OvertoneDiscord\" Header=\"Discord status: show the song you're playing in Discord\"/>"
           L"<ToggleSwitch x:Name=\"OvertonePreview\" Header=\"Preview mode: hide your account and fake the playlist names, for screenshots\"/>"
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

// Shows one tab of the page (0 = Themes, 1 = Settings).
void ShowTab(UiState& s, int tab) {
    if (!s.page) return;
    auto themes = Named<mux::FrameworkElement>(s.page, L"OvertoneThemesTab");
    auto settings = Named<mux::FrameworkElement>(s.page, L"OvertoneSettingsTab");
    if (!themes || !settings) return;
    themes.Visibility(tab == 0 ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    settings.Visibility(tab == 1 ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    if (auto title = Named<muxc::TextBlock>(s.page, L"OvertonePageTitle")) title.Text(tab == 0 ? L"Themes" : L"Settings");
    AnimateIn(tab == 0 ? themes : settings);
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
                ShowTab(State(), item && item.Name() == L"OvertoneTabSettings" ? 1 : 0);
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
    if (auto eq = Named<muxc::ComboBox>(page, L"OvertoneEq"))
        eq.SelectionChanged([tagOf](wf::IInspectable const& sender, auto&&) {
            if (State().syncing) return;
            const std::wstring tag = tagOf(sender);
            if (tag == L"genre") ot::extras::SetGenreEq(true);
            else if (tag.empty() || tag == L"off") { ot::extras::SetGenreEq(false); ot::extras::SetCustomEq(L""); }
            else ot::extras::SetCustomEq(tag);  // a custom preset: clears genre EQ inside
        });
    if (auto discord = Named<muxc::ToggleSwitch>(page, L"OvertoneDiscord"))
        discord.Toggled([](wf::IInspectable const& sender, auto&&) {
            if (!State().syncing) ot::extras::SetDiscord(sender.as<muxc::ToggleSwitch>().IsOn());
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
            for (auto at = e.OriginalSource().try_as<mux::DependencyObject>(); at; at = muxm::VisualTreeHelper::GetParent(at))
                if ((st.row && at == st.row) || (st.page && at == st.page)) return;  // our row, or our page itself
            HidePage(st);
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
    if (auto eq = Named<muxc::ComboBox>(s.page, L"OvertoneEq")) {
        const std::wstring tag = ot::extras::GenreEq() ? L"genre" : ot::extras::CustomEq().empty() ? L"off" : ot::extras::CustomEq();
        for (uint32_t i = 0; i < eq.Items().Size(); ++i)
            if (auto item = eq.Items().GetAt(i).try_as<muxc::ComboBoxItem>();
                item && std::wstring(winrt::unbox_value_or<winrt::hstring>(item.Tag(), L"")) == tag) { eq.SelectedIndex(int(i)); break; }
    }
    if (auto discord = Named<muxc::ToggleSwitch>(s.page, L"OvertoneDiscord")) discord.IsOn(ot::extras::Discord());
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
}

void EjectPage(UiState& s) {
    HidePage(s);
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

void StopArtwork(UiState& s) {  // on detach, when the engine also drops its cached values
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

bool IsFunctionValue(const std::wstring& value) {
    std::wstring v = Lower(Trim(value));
    return v.rfind(L"acrylic(", 0) == 0 || v.rfind(L"linear(", 0) == 0 || v.rfind(L"radial(", 0) == 0 ||
           v.rfind(L"artwork(", 0) == 0;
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
            s.sources.push_back(std::move(x));
            return true;
        }
    } catch (...) {
    }
    return false;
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
        PlaceRow(s);
        if (s.pageOpen) FillCards(s);
        if (s.nav) ot::player::Attach(s.nav, theme.Var(L"accent"));
        if (s.artTimer) {  // brushes stay cached by the engine, so only pause or resume their refresh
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
