// Overtone theme language: a small CSS-like format that targets XAML elements.
//
//   @accent: #FFFF2D55;                         variables, declared before use
//   Grid#RootGrid { Background: #FF0B0B10; }    Type#Name selector
//   #SidebarPane TextBlock { Foreground: @accent; }   descendant selector
//   NavigationView > Grid { CornerRadius: 12; }  direct-child selector
//   TextBlock { Foreground: unset; }            'unset' clears Overtone's value
//
// Types match by short name (Grid) or full name (Microsoft.UI.Xaml.Controls.Grid),
// case-insensitive. Later rules win over earlier ones.
#pragma once
#include <string>
#include <unordered_map>
#include <vector>

namespace ot {

struct Compound {
    std::wstring type;        // empty = any type
    std::wstring name;        // empty = any name
    bool childOfPrev = false; // '>' combinator: must be a direct child of the previous part
};

struct Selector {
    std::vector<Compound> parts;  // ancestor ... subject
};

struct Decl {
    std::wstring prop;
    std::wstring value;
};

struct Rule {
    std::vector<Selector> selectors;
    std::vector<Decl> decls;
};

struct Theme {
    std::vector<Rule> rules;
    std::vector<std::wstring> warnings;
    // @variables. A few have meaning beyond substitution:
    //   @title, @desc, @preview (three colors)  shown in the Themes picker
    //   @backdrop: clear | acrylic | mica | mica-alt | acrylic(...)   window material behind the app
    std::unordered_map<std::wstring, std::wstring> vars;

    std::wstring Var(const std::wstring& name) const {
        auto it = vars.find(name);
        return it == vars.end() ? std::wstring() : it->second;
    }
};

struct PathEntry {
    std::wstring type;
    std::wstring name;
};

Theme ParseTheme(const std::wstring& text);

// path[0] is the element itself, path[1] its parent, and so on up to the root.
bool RuleMatches(const Rule& rule, const std::vector<PathEntry>& path);

// Checks selector matching (child/descendant, a pathological wildcard chain) and the variable size cap.
bool ParserSelfCheck();

}  // namespace ot
