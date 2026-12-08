#include "theme.h"

#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <string_view>
#include <unordered_map>

namespace ot {
namespace {

std::wstring Trim(std::wstring_view s) {
    size_t b = 0, e = s.size();
    while (b < e && std::iswspace(s[b])) ++b;
    while (e > b && std::iswspace(s[e - 1])) --e;
    return std::wstring(s.substr(b, e - b));
}

bool IEquals(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}

std::wstring StripComments(const std::wstring& in) {
    std::wstring out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == L'/' && i + 1 < in.size() && in[i + 1] == L'*') {
            size_t end = in.find(L"*/", i + 2);
            if (end == std::wstring::npos) break;
            i = end + 1;
            continue;
        }
        out.push_back(in[i]);
    }
    return out;
}

Compound ParseCompound(std::wstring_view tok) {
    Compound c;
    size_t hash = tok.find(L'#');
    c.type = std::wstring(tok.substr(0, hash));
    if (hash != std::wstring_view::npos) c.name = std::wstring(tok.substr(hash + 1));
    if (c.type == L"*") c.type.clear();
    return c;
}

Selector ParseSelector(std::wstring_view s) {
    Selector sel;
    bool nextIsChild = false;
    size_t i = 0;
    while (i < s.size()) {
        if (std::iswspace(s[i])) { ++i; continue; }
        if (s[i] == L'>') { nextIsChild = true; ++i; continue; }
        size_t j = i;
        while (j < s.size() && !std::iswspace(s[j]) && s[j] != L'>') ++j;
        Compound c = ParseCompound(s.substr(i, j - i));
        c.childOfPrev = nextIsChild && !sel.parts.empty();
        nextIsChild = false;
        sel.parts.push_back(std::move(c));
        i = j;
    }
    return sel;
}

bool IsIdentChar(wchar_t ch) { return std::iswalnum(ch) || ch == L'_' || ch == L'-'; }

// Variables nest (@b: @a @a), so a hostile theme could double a value per line; values are capped.
constexpr size_t kMaxValue = 64 * 1024;

std::wstring Substitute(const std::wstring& value, const std::unordered_map<std::wstring, std::wstring>& vars) {
    if (value.find(L'@') == std::wstring::npos) return value;
    std::wstring out;
    for (size_t i = 0; i < value.size() && out.size() < kMaxValue;) {
        if (value[i] == L'@') {
            size_t j = i + 1;
            while (j < value.size() && IsIdentChar(value[j])) ++j;
            auto it = vars.find(value.substr(i + 1, j - i - 1));
            if (it != vars.end()) {
                out.append(it->second, 0, kMaxValue - std::min(out.size(), kMaxValue));
                i = j;
                continue;
            }
        }
        out.push_back(value[i++]);
    }
    return out;
}

bool CompoundMatches(const Compound& c, const PathEntry& e) {
    if (!c.name.empty() && !IEquals(c.name, e.name)) return false;
    if (c.type.empty()) return true;
    if (IEquals(c.type, e.type)) return true;
    size_t dot = e.type.rfind(L'.');
    return dot != std::wstring::npos && IEquals(c.type, std::wstring_view(e.type).substr(dot + 1));
}

// `failed` remembers (part, at) pairs that cannot match, so selectors like `#A * * * * B` stay linear
// instead of trying every combination of ancestors.
bool MatchFrom(const Selector& sel, size_t part, const std::vector<PathEntry>& path, size_t at, std::vector<char>& failed) {
    char& known = failed[part * path.size() + at];
    if (known) return false;
    bool ok = CompoundMatches(sel.parts[part], path[at]);
    if (ok && part > 0) {
        if (sel.parts[part].childOfPrev) {
            ok = at + 1 < path.size() && MatchFrom(sel, part - 1, path, at + 1, failed);
        } else {
            ok = false;
            for (size_t up = at + 1; up < path.size() && !ok; ++up) ok = MatchFrom(sel, part - 1, path, up, failed);
        }
    }
    if (!ok) known = 1;
    return ok;
}

}  // namespace

Theme ParseTheme(const std::wstring& raw) {
    Theme theme;
    const std::wstring text = StripComments(raw);
    std::unordered_map<std::wstring, std::wstring> vars;

    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::iswspace(text[i])) ++i;
        if (i >= text.size()) break;

        if (text[i] == L'@') {  // @name: value;
            size_t semi = text.find(L';', i);
            if (semi == std::wstring::npos) { theme.warnings.push_back(L"variable without ';' at end of file"); break; }
            std::wstring stmt = text.substr(i + 1, semi - i - 1);
            size_t colon = stmt.find(L':');
            if (colon != std::wstring::npos) vars[Trim(std::wstring_view(stmt).substr(0, colon))] =
                Substitute(Trim(std::wstring_view(stmt).substr(colon + 1)), vars);
            i = semi + 1;
            continue;
        }

        size_t open = text.find(L'{', i);
        if (open == std::wstring::npos) { theme.warnings.push_back(L"text after the last rule was ignored"); break; }
        size_t close = text.find(L'}', open);
        if (close == std::wstring::npos) { theme.warnings.push_back(L"rule without closing '}'"); break; }

        Rule rule;
        std::wstring_view sels(text.data() + i, open - i);
        size_t s = 0;
        while (s <= sels.size()) {
            size_t comma = sels.find(L',', s);
            if (comma == std::wstring_view::npos) comma = sels.size();
            Selector sel = ParseSelector(sels.substr(s, comma - s));
            if (!sel.parts.empty()) rule.selectors.push_back(std::move(sel));
            s = comma + 1;
        }

        std::wstring_view body(text.data() + open + 1, close - open - 1);
        size_t d = 0;
        while (d < body.size()) {
            size_t semi = body.find(L';', d);
            if (semi == std::wstring_view::npos) semi = body.size();
            std::wstring_view decl = body.substr(d, semi - d);
            size_t colon = decl.find(L':');
            if (colon != std::wstring_view::npos) {
                Decl out{Trim(decl.substr(0, colon)), Substitute(Trim(decl.substr(colon + 1)), vars)};
                if (!out.prop.empty() && !out.value.empty()) rule.decls.push_back(std::move(out));
            } else if (!Trim(decl).empty()) {
                theme.warnings.push_back(L"declaration without ':' : " + Trim(decl));
            }
            d = semi + 1;
        }

        if (!rule.selectors.empty() && !rule.decls.empty()) theme.rules.push_back(std::move(rule));
        i = close + 1;
    }
    theme.vars = std::move(vars);
    return theme;
}

bool RuleMatches(const Rule& rule, const std::vector<PathEntry>& path) {
    if (path.empty()) return false;
    thread_local std::vector<char> failed;
    for (const auto& sel : rule.selectors) {
        if (sel.parts.size() > path.size()) continue;  // cannot match; also keeps the recursion shallow
        failed.assign(sel.parts.size() * path.size(), 0);
        if (MatchFrom(sel, sel.parts.size() - 1, path, 0, failed)) return true;
    }
    return false;
}

bool ParserSelfCheck() {
    auto first = [](const wchar_t* css) { return ParseTheme(css).rules.at(0); };
    const std::vector<PathEntry> path{{L"Microsoft.UI.Xaml.Controls.TextBlock", L""}, {L"Grid", L"Inner"},
                                      {L"Border", L""}, {L"Grid", L"PaneRoot"}, {L"SplitView", L"Root"}};
    bool ok = RuleMatches(first(L"#PaneRoot TextBlock { a: b; }"), path) &&
              RuleMatches(first(L"SplitView > Grid#PaneRoot TextBlock { a: b; }"), path) &&
              !RuleMatches(first(L"SplitView > Border TextBlock { a: b; }"), path) &&
              !RuleMatches(first(L"#PaneRoot > TextBlock { a: b; }"), path);
    std::vector<PathEntry> deep(80, PathEntry{L"Grid", L""});  // would take ~10^11 steps without the memo
    deep[0].type = L"TextBlock";
    ok = ok && !RuleMatches(first(L"#Nope * * * * * * * * * * TextBlock { a: b; }"), deep);
    std::wstring bomb = L"@a: xxxxxxxx;";
    for (int i = 0; i < 40; ++i) bomb += L"@a: @a@a;";  // 2^40 characters if uncapped
    ok = ok && ParseTheme(bomb).Var(L"a").size() <= kMaxValue;
    return ok;
}

}  // namespace ot
