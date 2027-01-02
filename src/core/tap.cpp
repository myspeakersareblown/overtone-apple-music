// Overtone core: a XAML Diagnostics TAP (Test Authoring Package) that Windows loads into Apple Music.
//
// Flow:
//   1. overtone.exe calls InitializeXamlDiagnosticsEx(pid, this DLL, kTapClsid, dataDir).
//   2. The WinUI 3 runtime inside Apple Music loads us, creates our Tap and calls SetSite().
//   3. We subscribe to visual tree changes. Every element the app creates or removes is reported.
//   4. Work is queued per UI thread and done there: styling new elements, and clearing our values from
//      elements that leave the tree (popups, tooltips, recycled list items) so nothing ever sticks.
//   5. A watcher thread hot-reloads the theme and serves dump / restore / detach / attach commands.
//
// Invariant: every value Overtone sets is recorded in g_applied with a strong reference to the element,
// and is cleared (ClearProperty) when the element leaves the tree, on theme change, restore and detach.
#include <windows.h>
#include <ocidl.h>
#include <weakreference.h>
#include <xamlOM.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "../shared/overtone.h"
#include "core.h"
#include "log.h"
#include "theme.h"

using ot::log::Write;

namespace {

constexpr UINT WM_OT_FLUSH = WM_APP + 0x4F1;
constexpr UINT WM_OT_RELOAD = WM_APP + 0x4F2;
constexpr UINT WM_OT_RESTORE = WM_APP + 0x4F3;
constexpr UINT WM_OT_DETACH = WM_APP + 0x4F4;
constexpr UINT WM_OT_DUMP = WM_APP + 0x4F5;
constexpr UINT WM_OT_SELFTEST = WM_APP + 0x4F6;
constexpr UINT WM_OT_PAGE = WM_APP + 0x4F7;
constexpr UINT WM_OT_SMARTSHUFFLE = WM_APP + 0x4F8;
constexpr wchar_t kMsgWndClass[] = L"Overtone.Core.Msg";

HMODULE g_module = nullptr;

struct Node {
    std::wstring type;
    std::wstring name;
    InstanceHandle parent = 0;
    DWORD thread = 0;
    unsigned long long seq = 0;
};

struct PropInfo {
    bool ok = false;
    unsigned index = 0;
    std::wstring type;
};

// One element Overtone has changed: a strong reference to it plus the property indices it set.
struct Applied {
    IInspectable* obj = nullptr;
    DWORD tid = 0;
    std::vector<unsigned> props;
};

// A value Overtone created (a brush, a Thickness...). Held strongly: once no element uses it, Windows
// would destroy it and its handle would go stale.
struct CachedValue {
    InstanceHandle handle = 0;
    IInspectable* obj = nullptr;
    DWORD tid = 0;
};

struct ThreadQueue {
    std::vector<InstanceHandle> apply;    // elements that entered the tree
    std::vector<InstanceHandle> removed;  // elements that left it
    std::vector<Applied> clear;           // our values on elements that left it
    bool posted = false;
};

// ---- shared state (guarded by g_lock; never hold it while calling into XAML) ----
std::mutex g_lock;
IXamlDiagnostics* g_diag = nullptr;
IVisualTreeService3* g_svc = nullptr;
IVisualTreeServiceCallback2* g_callback = nullptr;
std::wstring g_dataDir;
std::unordered_map<InstanceHandle, Node> g_nodes;
std::unordered_map<InstanceHandle, std::vector<InstanceHandle>> g_children;
unsigned long long g_seq = 0;
std::unordered_map<DWORD, HWND> g_uiWindows;
std::unordered_map<DWORD, ThreadQueue> g_queues;
std::shared_ptr<const ot::Theme> g_theme;
std::wstring g_themeText;
std::wstring g_themeName;
std::unordered_map<std::wstring, PropInfo> g_propCache;         // "Type|Prop" -> index/type
std::unordered_map<std::wstring, CachedValue> g_valueCache;  // "tid|Type|Value" -> instance
std::unordered_map<InstanceHandle, Applied> g_applied;
std::unordered_map<InstanceHandle, std::wstring> g_annotations;  // dump text, filled on UI threads
std::unordered_map<std::wstring, bool> g_warned;
std::atomic<bool> g_attached{false};
std::atomic<bool> g_paused{false};  // after `overtone restore`, until the next reload
std::atomic<bool> g_preview{false};  // preview mode: hide the account name and picture for screenshots
std::atomic<long> g_threadsPending{0};
std::atomic<WPARAM> g_round{0};  // RunOnAllUiThreads round; answers carry it in wParam
std::atomic<long> g_setOk{0}, g_setFailed{0};  // per-reload statistics for the log

HANDLE g_evtReady = nullptr, g_evtReload = nullptr, g_evtRestore = nullptr, g_evtDump = nullptr,
       g_evtDumped = nullptr, g_evtDetach = nullptr, g_evtAttach = nullptr, g_evtStop = nullptr,
       g_evtThreadsDone = nullptr, g_evtSelfTest = nullptr, g_evtPage = nullptr, g_evtSmartShuffle = nullptr;

bool WarnOnce(const std::wstring& key) {
    std::lock_guard g(g_lock);
    return g_warned.emplace(key, true).second;
}

// ---------------------------------------------------------------- files and theme

std::wstring ReadUtf8File(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF) bytes.erase(0, 3);
    if (bytes.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), out.data(), n);
    return out;
}

std::wstring ReadIni(const std::wstring& key, const std::wstring& fallback) {
    std::wistringstream lines(ReadUtf8File(g_dataDir + L"\\overtone.ini"));
    std::wstring line;
    const std::wstring prefix = key + L"=";
    while (std::getline(lines, line)) {
        if (line.rfind(prefix, 0) == 0) {
            std::wstring v = line.substr(prefix.size());
            while (!v.empty() && (v.back() == L'\r' || v.back() == L' ')) v.pop_back();
            return v;
        }
    }
    return fallback;
}

// Returns true when the theme actually changed.
bool LoadTheme() try {
    std::wstring name = ReadIni(L"theme", L"midnight");
    std::wstring text = name == L"none" ? L"" : ReadUtf8File(g_dataDir + L"\\themes\\" + name + L".css");
    // Preview mode: hide the account name and picture so screenshots leak nothing. Appended to the theme so the
    // existing engine applies and restores it; toggling changes the text, which forces a reload.
    if (g_preview) text += L"\nTextBlock#lowerAccountName { Opacity: 0; }\nViewbox#UserIconBox { Opacity: 0; }\n";
    {
        std::lock_guard g(g_lock);
        if (g_theme && text == g_themeText && name == g_themeName) return false;
    }
    auto theme = std::make_shared<ot::Theme>(ot::ParseTheme(text));
    Write(L"theme '%s': %zu rule(s), %zu warning(s)", name.c_str(), theme->rules.size(), theme->warnings.size());
    for (const auto& w : theme->warnings) Write(L"  warning: %s", w.c_str());
    std::lock_guard g(g_lock);
    g_theme = theme;
    g_themeText = std::move(text);
    g_themeName = std::move(name);
    return true;
} catch (...) {  // e.g. out of memory on an enormous theme file; keep the current theme
    Write(L"theme could not be loaded; keeping the current one");
    return false;
}

// ---------------------------------------------------------------- XAML property plumbing

void FreeChain(unsigned srcCount, PropertyChainSource* srcs, unsigned valCount, PropertyChainValue* vals) {
    for (unsigned i = 0; i < srcCount; ++i) {
        SysFreeString(srcs[i].TargetType);
        SysFreeString(srcs[i].Name);
        SysFreeString(srcs[i].SrcInfo.FileName);
        SysFreeString(srcs[i].SrcInfo.Hash);
    }
    for (unsigned i = 0; i < valCount; ++i) {
        SysFreeString(vals[i].Type);
        SysFreeString(vals[i].DeclaringType);
        SysFreeString(vals[i].ValueType);
        SysFreeString(vals[i].ItemType);
        SysFreeString(vals[i].Value);
        SysFreeString(vals[i].PropertyName);
    }
    CoTaskMemFree(srcs);
    CoTaskMemFree(vals);
}

PropInfo LookupProp(InstanceHandle h, const std::wstring& elemType, const std::wstring& prop) {
    const std::wstring key = elemType + L"|" + prop;
    {
        std::lock_guard g(g_lock);
        auto it = g_propCache.find(key);
        if (it != g_propCache.end()) return it->second;
    }

    PropInfo info;
    unsigned idx = 0;
    const bool haveIndex = SUCCEEDED(g_svc->GetPropertyIndex(h, prop.c_str(), &idx));

    unsigned srcCount = 0, valCount = 0;
    PropertyChainSource* srcs = nullptr;
    PropertyChainValue* vals = nullptr;
    if (SUCCEEDED(g_svc->GetPropertyValuesChain(h, &srcCount, &srcs, &valCount, &vals))) {
        for (unsigned i = 0; i < valCount; ++i) {
            const bool hit = haveIndex ? vals[i].Index == idx
                                       : (vals[i].PropertyName && _wcsicmp(vals[i].PropertyName, prop.c_str()) == 0);
            if (hit) {
                info.ok = true;
                info.index = vals[i].Index;
                info.type = vals[i].Type ? vals[i].Type : L"";
                break;
            }
        }
        FreeChain(srcCount, srcs, valCount, vals);
    }
    if (!info.ok && haveIndex) {  // property exists but has no entry in the chain; guess its type later
        info.ok = true;
        info.index = idx;
    }

    // Colours that are not brushes (KaraokeLyricsLine.SungColor): don't let ConcreteType guess a brush
    if (info.ok && info.type.empty() && prop.size() > 5 && _wcsicmp(prop.c_str() + prop.size() - 5, L"Color") == 0) info.type = L"Windows.UI.Color";

    if (info.ok) Write(L"property %s.%s -> index %u, type '%s'", elemType.c_str(), prop.c_str(), info.index, info.type.c_str());
    else Write(L"property %s.%s not found", elemType.c_str(), prop.c_str());

    std::lock_guard g(g_lock);
    g_propCache[key] = info;
    return info;
}

// Picks the concrete type to instantiate for a property value.
std::wstring ConcreteType(const std::wstring& propType, const std::wstring& value) {
    std::wstring t = propType;
    if (t.empty()) {
        if (!value.empty() && value[0] == L'#') t = L"Microsoft.UI.Xaml.Media.Brush";
        else return {};
    }
    size_t dot = t.rfind(L'.');
    std::wstring shortName = dot == std::wstring::npos ? t : t.substr(dot + 1);
    if (shortName == L"Brush") {  // abstract Brush -> SolidColorBrush in the same namespace
        std::wstring ns = dot == std::wstring::npos ? L"Microsoft.UI.Xaml.Media" : t.substr(0, dot);
        t = ns + L".SolidColorBrush";
    }
    return t;
}

bool MakeValue(const std::wstring& propType, const std::wstring& value, InstanceHandle& out) {
    const bool function = ot::ui::IsFunctionValue(value);
    const std::wstring type = function ? L"fn" : ConcreteType(propType, value);
    if (type.empty()) return false;
    // Brushes and other dependency objects belong to one UI thread, so cache per thread.
    const std::wstring key = std::to_wstring(GetCurrentThreadId()) + L"|" + type + L"|" + value;
    // XAML Diagnostics unregisters a value's handle as soon as any ClearProperty removes it from an element,
    // even while other elements still use it. So never trust a cached handle: re-derive it from the object
    // we hold (this re-registers it when needed).
    CachedValue cached;
    {
        std::lock_guard g(g_lock);
        auto it = g_valueCache.find(key);
        if (it != g_valueCache.end()) cached = it->second;
    }
    if (cached.obj) {
        InstanceHandle fresh = 0;
        if ((SUCCEEDED(g_diag->GetHandleFromIInspectable(cached.obj, &fresh)) && fresh) ||
            (SUCCEEDED(g_diag->RegisterInstance(cached.obj, &fresh)) && fresh)) {
            out = fresh;
            return true;
        }
    }
    if (cached.handle) {  // could not refresh: forget it and build the value again
        std::lock_guard g(g_lock);
        g_valueCache.erase(key);
    }
    if (cached.obj) cached.obj->Release();
    IInspectable* obj = nullptr;
    if (function) {
        if (!ot::ui::MakeFunctionValue(value, out, &obj)) {
            if (WarnOnce(L"make|" + value)) Write(L"cannot build value '%s'", value.c_str());
            return false;
        }
    } else {
        BSTR bType = SysAllocString(type.c_str());
        BSTR bValue = SysAllocString(value.c_str());
        HRESULT hr = g_svc->CreateInstance(bType, bValue, &out);
        SysFreeString(bType);
        SysFreeString(bValue);
        if (FAILED(hr)) {
            if (WarnOnce(L"make|" + type + value)) Write(L"cannot create %s from '%s' (0x%08X)", type.c_str(), value.c_str(), hr);
            return false;
        }
        g_diag->GetIInspectableFromHandle(out, &obj);  // may be null for plain values; that is fine
    }
    std::lock_guard g(g_lock);
    g_valueCache[key] = {out, obj, GetCurrentThreadId()};
    return true;
}

// Releases the values this UI thread created (on that thread, since they belong to it).
void ReleaseValues(DWORD tid) {
    std::vector<IInspectable*> objs;
    {
        std::lock_guard g(g_lock);
        for (auto it = g_valueCache.begin(); it != g_valueCache.end();) {
            if (it->second.tid != tid) { ++it; continue; }
            if (it->second.obj) objs.push_back(it->second.obj);
            it = g_valueCache.erase(it);
        }
    }
    for (auto* o : objs) o->Release();
}

void RecordApplied(InstanceHandle h, unsigned index) {
    bool needObj = false;
    {
        std::lock_guard g(g_lock);
        auto& a = g_applied[h];
        if (std::find(a.props.begin(), a.props.end(), index) == a.props.end()) a.props.push_back(index);
        needObj = a.obj == nullptr;
        a.tid = GetCurrentThreadId();
    }
    if (!needObj) return;
    IInspectable* obj = nullptr;
    if (FAILED(g_diag->GetIInspectableFromHandle(h, &obj)) || !obj) return;
    std::lock_guard g(g_lock);
    auto it = g_applied.find(h);
    if (it != g_applied.end() && !it->second.obj) it->second.obj = obj;
    else obj->Release();
}

// Clears our values from one element that is still on screen. Use the tree's handle as is: asking Windows for
// another one re-registers the element and invalidates the tree's.
void ClearApplied(InstanceHandle h, Applied& a) {
    for (unsigned idx : a.props) g_svc->ClearProperty(h, idx);
    if (a.obj) a.obj->Release();
    a.obj = nullptr;
    a.props.clear();
}

// Clears our values from elements that left the tree, but only from those Apple Music itself still keeps (it may
// show them again). First let go of all of them: our references alone would keep parts of a deleted list row
// alive, and those still point at the row, so changing them crashes (searching in a playlist deletes hundreds).
void ClearRemoved(std::vector<Applied>& removed) {
    std::vector<IWeakReference*> weak(removed.size());
    for (size_t i = 0; i < removed.size(); ++i) {
        IWeakReferenceSource* src = nullptr;
        if (removed[i].obj && !removed[i].props.empty() && SUCCEEDED(removed[i].obj->QueryInterface(IID_PPV_ARGS(&src)))) {
            src->GetWeakReference(&weak[i]);
            src->Release();
        }
    }
    for (auto& a : removed) {
        if (a.obj) a.obj->Release();
        a.obj = nullptr;
    }
    for (size_t i = 0; i < removed.size(); ++i) {
        if (!weak[i]) continue;
        IInspectable* obj = nullptr;
        weak[i]->Resolve(__uuidof(IInspectable), &obj);
        weak[i]->Release();
        if (!obj) continue;  // gone with its row
        InstanceHandle h = 0;
        if (!ot::ui::LostItsRow(obj) && ((SUCCEEDED(g_diag->GetHandleFromIInspectable(obj, &h)) && h) ||
                                         (SUCCEEDED(g_diag->RegisterInstance(obj, &h)) && h)))
            for (unsigned idx : removed[i].props) g_svc->ClearProperty(h, idx);
        obj->Release();
    }
}

void SetOne(InstanceHandle h, const std::wstring& elemType, const ot::Decl& d) {
    PropInfo p = LookupProp(h, elemType, d.prop);
    if (!p.ok) return;
    if (_wcsicmp(d.value.c_str(), L"unset") == 0) {  // a later rule handing the property back to Apple Music
        bool had = false;
        {
            std::lock_guard g(g_lock);
            auto it = g_applied.find(h);
            if (it != g_applied.end()) {
                auto& props = it->second.props;
                auto at = std::find(props.begin(), props.end(), p.index);
                if (at != props.end()) props.erase(at), had = true;
            }
        }
        if (had) g_svc->ClearProperty(h, p.index);
        return;
    }
    InstanceHandle v = 0;
    if (!MakeValue(p.type, d.value, v)) return;
    HRESULT hr = g_svc->SetProperty(h, v, p.index);
    if (FAILED(hr)) {
        ++g_setFailed;
        if (WarnOnce(L"set|" + elemType + L"|" + d.prop))
            Write(L"SetProperty %s.%s = %s failed (0x%08X)", elemType.c_str(), d.prop.c_str(), d.value.c_str(), hr);
        return;
    }
    ++g_setOk;
    RecordApplied(h, p.index);
}

bool NodeInfo(InstanceHandle h, std::wstring& type, std::wstring& name) {
    std::lock_guard g(g_lock);
    auto it = g_nodes.find(h);
    if (it == g_nodes.end()) return false;
    type = it->second.type;
    name = it->second.name;
    return true;
}

void ApplyRules(InstanceHandle h, const ot::Theme& theme) {
    std::vector<ot::PathEntry> path;
    {
        std::lock_guard g(g_lock);
        InstanceHandle cur = h;
        for (int depth = 0; cur && depth < 512; ++depth) {
            auto it = g_nodes.find(cur);
            if (it == g_nodes.end()) break;
            path.push_back({it->second.type, it->second.name});
            cur = it->second.parent;
        }
    }
    if (path.empty()) return;
    for (const auto& rule : theme.rules) {
        if (!ot::RuleMatches(rule, path)) continue;
        for (const auto& d : rule.decls) SetOne(h, path[0].type, d);
    }
}

// ---------------------------------------------------------------- UI-thread work

void FlushPending(DWORD tid) {
    ThreadQueue q;
    std::shared_ptr<const ot::Theme> theme;
    {
        std::lock_guard g(g_lock);
        auto it = g_queues.find(tid);
        if (it == g_queues.end()) return;
        q = std::move(it->second);
        it->second = ThreadQueue{};
        theme = g_theme;
    }
    ClearRemoved(q.clear);
    for (InstanceHandle h : q.removed) ot::ui::OnElementRemoved(h);
    if (!g_attached || g_paused) return;

    bool uiChanged = false;
    for (InstanceHandle h : q.apply) {
        std::wstring type, name;
        if (!NodeInfo(h, type, name)) continue;
        uiChanged |= ot::ui::OnElement(h, type, name);
        if (theme && !theme->rules.empty()) ApplyRules(h, *theme);
    }
    if (uiChanged && theme) ot::ui::ApplyTheme(*theme);
}

void RestoreThread(DWORD tid) {
    std::vector<std::pair<InstanceHandle, Applied>> undo;
    {
        std::lock_guard g(g_lock);
        for (auto it = g_applied.begin(); it != g_applied.end();) {
            if (it->second.tid != tid) { ++it; continue; }
            undo.emplace_back(it->first, std::move(it->second));
            it = g_applied.erase(it);
        }
    }
    for (auto& [h, a] : undo) ClearApplied(h, a);
    if (!undo.empty()) Write(L"cleared Overtone values from %zu element(s) on thread %lu", undo.size(), tid);
}

void QueueAllForThread(DWORD tid) {
    std::lock_guard g(g_lock);
    std::vector<std::pair<unsigned long long, InstanceHandle>> order;
    for (auto& [h, n] : g_nodes)
        if (n.thread == tid) order.emplace_back(n.seq, h);
    std::sort(order.begin(), order.end());
    auto& q = g_queues[tid];
    for (auto& [seq, h] : order) q.apply.push_back(h);
}

void AnnotateThread(DWORD tid) {
    std::vector<std::pair<InstanceHandle, std::wstring>> todo;
    {
        std::lock_guard g(g_lock);
        for (auto& [h, n] : g_nodes)
            if (n.thread == tid) todo.emplace_back(h, n.type);
    }
    std::vector<std::pair<InstanceHandle, std::wstring>> notes;
    for (auto& [h, type] : todo) {
        std::wstring d = ot::ui::Describe(h, type);
        if (!d.empty()) notes.emplace_back(h, std::move(d));
    }
    std::lock_guard g(g_lock);
    for (auto& [h, d] : notes) g_annotations[h] = std::move(d);
}

void ThreadDone(WPARAM round) {
    if (round == g_round && --g_threadsPending <= 0) SetEvent(g_evtThreadsDone);
}

// Round-trips one TextBlock's Foreground through the engine's value path (set, clear, set again with the
// cached value, which XAML Diagnostics unregisters on clear) and logs the player checks.
void SelfTest(DWORD tid) {
    InstanceHandle h = 0;
    {
        std::lock_guard g(g_lock);
        for (auto& [handle, n] : g_nodes)
            if (n.thread == tid && n.type == L"Microsoft.UI.Xaml.Controls.TextBlock") { h = handle; break; }
    }
    if (!h) { Write(L"selftest: no TextBlock on thread %lu", tid); return; }
    const unsigned idx = LookupProp(h, L"Microsoft.UI.Xaml.Controls.TextBlock", L"Foreground").index;
    // The engine's path: a cached value, cleared elsewhere, re-derived from the held object.
    InstanceHandle cachedHandle = 0;
    const bool made = MakeValue(L"Microsoft.UI.Xaml.Media.Brush", L"#FF3366FF", cachedHandle);
    Write(L"selftest: engine set         0x%08X", made ? g_svc->SetProperty(h, cachedHandle, idx) : E_FAIL);
    Write(L"selftest: clear              0x%08X", g_svc->ClearProperty(h, idx));
    InstanceHandle again = 0;
    const bool remade = MakeValue(L"Microsoft.UI.Xaml.Media.Brush", L"#FF3366FF", again);
    Write(L"selftest: engine set again   0x%08X (handle %s)", remade ? g_svc->SetProperty(h, again, idx) : E_FAIL,
          again == cachedHandle ? L"same" : L"re-registered");
    Write(L"selftest: clear              0x%08X", g_svc->ClearProperty(h, idx));
    Write(L"selftest: theme parser       %s", ot::ParserSelfCheck() ? L"ok" : L"FAILED");
    ot::player::LogState();
}

LRESULT CALLBACK MsgWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    const DWORD tid = GetCurrentThreadId();
    try {  // an exception escaping a window procedure would take Apple Music down
    switch (msg) {
    case WM_OT_FLUSH:
        FlushPending(tid);
        return 0;
    case WM_OT_RELOAD: {
        g_paused = false;
        RestoreThread(tid);
        ot::ui::StopArtwork();  // no element uses the last theme's brushes and covers any more: free them
        ReleaseValues(tid);
        QueueAllForThread(tid);
        g_setOk = 0;
        g_setFailed = 0;
        FlushPending(tid);
        Write(L"theme applied on thread %lu: %ld value(s) set, %ld failed", tid, g_setOk.load(), g_setFailed.load());
        std::shared_ptr<const ot::Theme> theme;
        { std::lock_guard g(g_lock); theme = g_theme; }
        if (theme && g_attached) ot::ui::ApplyTheme(*theme);
        return 0;
    }
    case WM_OT_RESTORE:
        RestoreThread(tid);
        return 0;
    case WM_OT_DETACH:
        FlushPending(tid);  // drain queued clears first
        RestoreThread(tid);
        ot::ui::Eject();
        ReleaseValues(tid);
        ThreadDone(wp);
        return 0;
    case WM_OT_DUMP:
        AnnotateThread(tid);
        ThreadDone(wp);
        return 0;
    case WM_OT_SELFTEST:
        SelfTest(tid);
        return 0;
    case WM_OT_PAGE:
        ot::ui::OpenThemesPage();
        return 0;
    case WM_OT_SMARTSHUFFLE:
        ot::player::ToggleSmartShuffle();
        return 0;
        return 0;
    }
    } catch (...) {
        Write(L"message 0x%X failed", msg);
        if (msg == WM_OT_DETACH || msg == WM_OT_DUMP) ThreadDone(wp);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND EnsureUiWindow(DWORD tid) {
    {
        std::lock_guard g(g_lock);
        auto it = g_uiWindows.find(tid);
        if (it != g_uiWindows.end()) return it->second;
    }
    static std::once_flag once;
    std::call_once(once, [] {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = MsgWndProc;
        wc.hInstance = g_module;
        wc.lpszClassName = kMsgWndClass;
        RegisterClassExW(&wc);
    });
    HWND hwnd = CreateWindowExW(0, kMsgWndClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_module, nullptr);
    Write(L"UI thread %lu: message window %p", tid, hwnd);
    std::lock_guard g(g_lock);
    g_uiWindows[tid] = hwnd;
    return hwnd;
}

void PostToAllUiThreads(UINT msg) {
    std::vector<HWND> wnds;
    {
        std::lock_guard g(g_lock);
        for (auto& [tid, hwnd] : g_uiWindows) wnds.push_back(hwnd);
    }
    for (HWND w : wnds) PostMessageW(w, msg, 0, 0);
}

// Posts msg to every UI thread and waits until each has handled it.
void RunOnAllUiThreads(UINT msg, DWORD timeoutMs) {
    std::vector<HWND> wnds;
    {
        std::lock_guard g(g_lock);
        for (auto& [tid, hwnd] : g_uiWindows) wnds.push_back(hwnd);
    }
    if (wnds.empty()) return;
    ResetEvent(g_evtThreadsDone);
    const WPARAM round = ++g_round;
    g_threadsPending = static_cast<long>(wnds.size());
    for (HWND w : wnds)
        if (!PostMessageW(w, msg, round, 0)) ThreadDone(round);  // that UI thread is gone
    if (g_threadsPending > 0 && WaitForSingleObject(g_evtThreadsDone, timeoutMs) != WAIT_OBJECT_0)
        Write(L"UI threads did not answer message 0x%X within %lu ms", msg, timeoutMs);
}

// ---------------------------------------------------------------- dump

std::wstring ShortType(const std::wstring& t) {
    static const std::wstring winui = L"Microsoft.UI.Xaml.";
    if (t.rfind(winui, 0) == 0) return t.substr(t.rfind(L'.') + 1);
    return t;
}

void WriteDump() {
    std::wstring out;
    size_t count = 0;
    {
        std::lock_guard g(g_lock);
        std::vector<std::pair<unsigned long long, InstanceHandle>> roots;
        for (auto& [h, n] : g_nodes)
            if (!n.parent || !g_nodes.count(n.parent)) roots.emplace_back(n.seq, h);
        std::sort(roots.begin(), roots.end());

        auto sortedKids = [](InstanceHandle h) {
            std::vector<std::pair<unsigned long long, InstanceHandle>> kids;
            auto k = g_children.find(h);
            if (k != g_children.end())
                for (InstanceHandle c : k->second) {
                    auto n = g_nodes.find(c);
                    if (n != g_nodes.end()) kids.emplace_back(n->second.seq, c);
                }
            std::sort(kids.begin(), kids.end());
            return kids;
        };

        std::vector<std::pair<InstanceHandle, int>> stack;
        for (auto it = roots.rbegin(); it != roots.rend(); ++it) stack.emplace_back(it->second, 0);
        while (!stack.empty()) {
            auto [h, depth] = stack.back();
            stack.pop_back();
            const Node& n = g_nodes[h];
            out.append(static_cast<size_t>(depth) * 2, L' ');
            out += ShortType(n.type);
            if (!n.name.empty()) out += L" #" + n.name;
            auto note = g_annotations.find(h);
            if (note != g_annotations.end()) out += L"  " + note->second;
            out += L"\n";
            ++count;
            auto kids = sortedKids(h);
            for (auto it = kids.rbegin(); it != kids.rend(); ++it) stack.emplace_back(it->second, depth + 1);
        }
        g_annotations.clear();
    }
    const std::wstring path = g_dataDir + L"\\dumps\\tree.txt";
    int n = WideCharToMultiByte(CP_UTF8, 0, out.data(), static_cast<int>(out.size()), nullptr, 0, nullptr, nullptr);
    std::string bytes(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, out.data(), static_cast<int>(out.size()), bytes.data(), n, nullptr, nullptr);
    std::ofstream(path, std::ios::binary | std::ios::trunc).write(bytes.data(), bytes.size());
    Write(L"dumped %zu element(s) to %s", count, path.c_str());
}

// ---------------------------------------------------------------- attach / detach

bool Attach() {
    if (g_attached) return true;
    g_attached = true;
    g_paused = false;
    const ULONGLONG start = GetTickCount64();
    HRESULT hr = g_svc->AdviseVisualTreeChange(g_callback);
    size_t count;
    { std::lock_guard g(g_lock); count = g_nodes.size(); }
    Write(L"AdviseVisualTreeChange: 0x%08X, %zu element(s) in %llu ms", hr, count, GetTickCount64() - start);
    if (FAILED(hr)) { g_attached = false; return false; }
    SetEvent(g_evtReady);
    return true;
}

void Detach() {
    if (!g_attached) return;
    g_attached = false;  // new elements are no longer styled
    RunOnAllUiThreads(WM_OT_DETACH, 5000);
    HRESULT hr = g_svc->UnadviseVisualTreeChange(g_callback);
    size_t leftover;
    {
        std::lock_guard g(g_lock);
        leftover = g_applied.size();
        g_nodes.clear();
        g_children.clear();
        g_queues.clear();
        g_annotations.clear();
        g_valueCache.clear();  // normally already released per thread; handles die with the session anyway
        g_warned.clear();
    }
    ResetEvent(g_evtReady);
    Write(L"detached (unadvise 0x%08X, %zu element(s) still holding values)", hr, leftover);
}

// ---------------------------------------------------------------- watcher thread

HANDLE WatchDir(const std::wstring& dir) {
    HANDLE h = FindFirstChangeNotificationW(dir.c_str(), FALSE,
                                            FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME |
                                                FILE_NOTIFY_CHANGE_SIZE);
    return h == INVALID_HANDLE_VALUE ? CreateEventW(nullptr, TRUE, FALSE, nullptr) : h;  // never-signaled fallback
}

void WatchLoop() {
    HANDLE themesDir = WatchDir(g_dataDir + L"\\themes");
    HANDLE rootDir = WatchDir(g_dataDir);
    HANDLE waits[] = {g_evtStop, g_evtReload, g_evtDump, g_evtRestore, g_evtDetach, g_evtAttach, themesDir, rootDir, g_evtSelfTest, g_evtPage, g_evtSmartShuffle};
    for (;;) {
        DWORD r = WaitForMultipleObjects(ARRAYSIZE(waits), waits, FALSE, INFINITE);
        if (r == WAIT_OBJECT_0) break;
        switch (r - WAIT_OBJECT_0) {
        case 1:  // reload (forced)
            LoadTheme();
            if (g_attached) PostToAllUiThreads(WM_OT_RELOAD);
            break;
        case 2:  // dump
            if (g_attached) {
                RunOnAllUiThreads(WM_OT_DUMP, 5000);
                WriteDump();
            }
            SetEvent(g_evtDumped);
            break;
        case 3:  // restore
            g_paused = true;
            PostToAllUiThreads(WM_OT_RESTORE);
            break;
        case 4:  // detach
            Detach();
            break;
        case 5:  // attach
            LoadTheme();
            Attach();
            break;
        case 6:
        case 7: {  // file change: debounce, then reload only if the theme changed
            FindNextChangeNotification(waits[r - WAIT_OBJECT_0]);
            Sleep(120);
            if (LoadTheme() && g_attached) PostToAllUiThreads(WM_OT_RELOAD);
            break;
        }
        case 8:  // self test
            if (g_attached) PostToAllUiThreads(WM_OT_SELFTEST);
            break;
        case 9:  // open the Themes page
            if (g_attached) PostToAllUiThreads(WM_OT_PAGE);
            break;
        case 10:  // toggle Smart Shuffle
            if (g_attached) PostToAllUiThreads(WM_OT_SMARTSHUFFLE);
            break;
        default:
            Sleep(250);
            break;
        }
    }
    FindCloseChangeNotification(themesDir);
    FindCloseChangeNotification(rootDir);
}

// ---------------------------------------------------------------- the TAP COM object

class Tap final : public IObjectWithSite, public IVisualTreeServiceCallback2 {
public:
    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IObjectWithSite)) *ppv = static_cast<IObjectWithSite*>(this);
        else if (riid == __uuidof(IVisualTreeServiceCallback) || riid == __uuidof(IVisualTreeServiceCallback2))
            *ppv = static_cast<IVisualTreeServiceCallback2*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --m_refs;
        if (r == 0) delete this;
        return r;
    }

    // IObjectWithSite
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) override {
        if (!site) {
            if (g_evtStop) SetEvent(g_evtStop);
            if (g_svc && g_attached) g_svc->UnadviseVisualTreeChange(this);
            return S_OK;
        }
        if (m_site) return S_OK;  // already attached
        m_site = site;
        m_site->AddRef();
        site->QueryInterface(__uuidof(IXamlDiagnostics), reinterpret_cast<void**>(&g_diag));
        site->QueryInterface(__uuidof(IVisualTreeService3), reinterpret_cast<void**>(&g_svc));

        BSTR init = nullptr;
        if (g_diag) g_diag->GetInitializationData(&init);
        g_dataDir = init ? init : L"";
        SysFreeString(init);

        ot::log::Open(g_dataDir + L"\\logs\\core.log");
        Write(L"---- core loaded into pid %lu (diag=%p svc=%p)", GetCurrentProcessId(), g_diag, g_svc);
        if (!g_svc || !g_diag) return E_NOINTERFACE;

        const DWORD pid = GetCurrentProcessId();
        g_evtReady = CreateEventW(nullptr, TRUE, FALSE, ot::EventName(pid, ot::kEvtReady).c_str());
        g_evtReload = CreateEventW(nullptr, FALSE, FALSE, ot::EventName(pid, ot::kEvtReload).c_str());
        g_evtRestore = CreateEventW(nullptr, FALSE, FALSE, ot::EventName(pid, ot::kEvtRestore).c_str());
        g_evtDump = CreateEventW(nullptr, FALSE, FALSE, ot::EventName(pid, ot::kEvtDump).c_str());
        g_evtDumped = CreateEventW(nullptr, FALSE, FALSE, ot::EventName(pid, ot::kEvtDumped).c_str());
        g_evtDetach = CreateEventW(nullptr, FALSE, FALSE, ot::EventName(pid, ot::kEvtDetach).c_str());
        g_evtAttach = CreateEventW(nullptr, FALSE, FALSE, ot::EventName(pid, ot::kEvtAttach).c_str());
        g_evtSelfTest = CreateEventW(nullptr, FALSE, FALSE, ot::EventName(pid, ot::kEvtSelfTest).c_str());
        g_evtPage = CreateEventW(nullptr, FALSE, FALSE, ot::EventName(pid, ot::kEvtPage).c_str());
        g_evtSmartShuffle = CreateEventW(nullptr, FALSE, FALSE, ot::EventName(pid, ot::kEvtSmartShuffle).c_str());
        g_evtStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_evtThreadsDone = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        g_callback = this;

        LoadTheme();

        // AdviseVisualTreeChange replays the whole existing tree on the UI thread and blocks until it
        // is done, so it must be called from a thread of our own. That thread then runs the watcher.
        AddRef();
        HANDLE t = CreateThread(nullptr, 0, [](void* self) -> DWORD {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            try {
                Attach();  // on failure the watcher still runs, so `overtone` can retry the attach
                WatchLoop();
            } catch (...) {  // an exception escaping this thread would terminate Apple Music
                Write(L"watcher stopped by an unexpected error");
            }
            static_cast<Tap*>(self)->Release();
            CoUninitialize();
            return 0;
        }, this, 0, nullptr);
        if (t) CloseHandle(t);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** ppv) override {
        if (!m_site) { *ppv = nullptr; return E_FAIL; }
        return m_site->QueryInterface(riid, ppv);
    }

    // IVisualTreeServiceCallback
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation rel, VisualElement el,
                                                 VisualMutationType mutation) override {
        const DWORD tid = GetCurrentThreadId();
        HWND wnd = EnsureUiWindow(tid);
        bool post = false;
        {
            std::lock_guard g(g_lock);
            auto& q = g_queues[tid];
            if (mutation == Add) {
                auto [it, inserted] = g_nodes.try_emplace(el.Handle);
                Node& n = it->second;
                if (inserted || n.parent != rel.Parent) {
                    if (!inserted) Unlink(n.parent, el.Handle);
                    g_children[rel.Parent].push_back(el.Handle);
                }
                n.type = el.Type ? el.Type : L"";
                n.name = el.Name ? el.Name : L"";
                n.parent = rel.Parent;
                n.thread = tid;
                n.seq = ++g_seq;
                q.apply.push_back(el.Handle);
            } else {
                // The element and everything under it left the tree: drop them and queue our values for
                // clearing, so nothing Overtone set survives on objects the app may show again later.
                std::vector<InstanceHandle> stack{el.Handle};
                auto root = g_nodes.find(el.Handle);
                // our own elements never come back once removed, so there is nothing to clear on them
                const bool own = root != g_nodes.end() && root->second.name.rfind(L"Overtone", 0) == 0;
                if (root != g_nodes.end()) Unlink(root->second.parent, el.Handle);
                while (!stack.empty()) {
                    InstanceHandle cur = stack.back();
                    stack.pop_back();
                    auto kids = g_children.find(cur);
                    if (kids != g_children.end()) {
                        stack.insert(stack.end(), kids->second.begin(), kids->second.end());
                        g_children.erase(kids);
                    }
                    auto a = g_applied.find(cur);
                    if (a != g_applied.end()) {
                        if (own) a->second.props.clear();
                        q.clear.push_back(std::move(a->second));
                        g_applied.erase(a);
                    }
                    g_nodes.erase(cur);
                    q.removed.push_back(cur);
                }
            }
            if (!q.posted) { q.posted = true; post = true; }
        }
        if (post && !PostMessageW(wnd, WM_OT_FLUSH, 0, 0)) {  // the queue is full: the next change tries again
            std::lock_guard g(g_lock);
            g_queues[tid].posted = false;
        }
        return S_OK;
    }

    // IVisualTreeServiceCallback2
    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle, VisualElementState, LPCWSTR) override {
        return S_OK;
    }

private:
    static void Unlink(InstanceHandle parent, InstanceHandle child) {  // caller holds g_lock
        auto it = g_children.find(parent);
        if (it == g_children.end()) return;
        auto& v = it->second;
        v.erase(std::remove(v.begin(), v.end(), child), v.end());
    }

    std::atomic<ULONG> m_refs{1};
    IUnknown* m_site = nullptr;
};

class TapFactory final : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IClassFactory)) {
            *ppv = this;
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        auto* tap = new (std::nothrow) Tap();
        if (!tap) return E_OUTOFMEMORY;
        HRESULT hr = tap->QueryInterface(riid, ppv);
        tap->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
};

TapFactory g_factory;

}  // namespace

// ---------------------------------------------------------------- ot::core (used by ui.cpp)

namespace ot::core {
IXamlDiagnostics* Diag() { return g_diag; }
IVisualTreeService3* Tree() { return g_svc; }
const std::wstring& DataDir() { return g_dataDir; }
std::wstring ReadTextFile(const std::wstring& path) { return ReadUtf8File(path); }
std::wstring IniValue(const std::wstring& key, const std::wstring& fallback) { return ReadIni(key, fallback); }
std::wstring ActiveThemeName() { return ReadIni(L"theme", L"midnight"); }
void SetIniValue(const std::wstring& key, const std::wstring& value) {
    std::wstring ini = ReadUtf8File(g_dataDir + L"\\overtone.ini");
    std::wistringstream in(ini);
    std::wstring line, out;
    bool found = false;
    const std::wstring prefix = key + L"=";
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.rfind(prefix, 0) == 0) { line = prefix + value; found = true; }
        if (!line.empty()) out += line + L"\n";
    }
    if (!found) out += prefix + value + L"\n";
    int n = WideCharToMultiByte(CP_UTF8, 0, out.data(), static_cast<int>(out.size()), nullptr, 0, nullptr, nullptr);
    std::string bytes(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, out.data(), static_cast<int>(out.size()), bytes.data(), n, nullptr, nullptr);
    // Swapped in whole, so a crash or a reader half-way never sees an empty settings file.
    const std::wstring path = g_dataDir + L"\\overtone.ini", fresh = path + L".new";
    std::ofstream file(fresh, std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), bytes.size());
    file.close();
    if (file && MoveFileExW(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return;
    DeleteFileW(fresh.c_str());
    std::ofstream(path, std::ios::binary | std::ios::trunc).write(bytes.data(), bytes.size());  // someone has it open
}
// The watcher sees overtone.ini change and reloads once; no explicit signal (that reloaded twice).
void SetActiveTheme(const std::wstring& name) { SetIniValue(L"theme", name); }
void RequestDetach() { SetEvent(g_evtDetach); }
bool AutoStart() { return ReadIni(L"auto-start", L"0") == L"1"; }
void SetAutoStart(bool on) {  // the helper adds or removes its own sign-in entry when it starts or stops
    SetIniValue(L"auto-start", on ? L"1" : L"0");
    if (on) StartHelper(g_dataDir);
    else StopHelper();
    Write(L"start with Apple Music %s", on ? L"on" : L"off");
}
bool Preview() { return g_preview; }
void SetPreview(bool on) {  // not persisted: a screenshot mode, off again next run
    if (g_preview.exchange(on) == on) return;
    SetEvent(g_evtReload);  // the tap thread reloads the theme with/without the hide rules
}
}  // namespace ot::core

extern "C" HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
    if (clsid != ot::kTapClsid) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(riid, ppv);
}

// The core stays loaded for the life of Apple Music; unloading under live callbacks would crash it.
extern "C" HRESULT STDAPICALLTYPE DllCanUnloadNow() { return S_FALSE; }

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
    }
    return TRUE;
}
