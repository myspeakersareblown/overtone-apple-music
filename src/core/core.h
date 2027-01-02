// Internal interface between the tree/theme engine (tap.cpp) and the WinUI layer (ui.cpp).
#pragma once
#include <windows.h>
#include <ocidl.h>
#include <xamlOM.h>

#include <string>

#include "theme.h"

namespace ot::core {

IXamlDiagnostics* Diag();
IVisualTreeService3* Tree();
const std::wstring& DataDir();
std::wstring ReadTextFile(const std::wstring& path);
std::wstring IniValue(const std::wstring& key, const std::wstring& fallback);
std::wstring ActiveThemeName();
void SetActiveTheme(const std::wstring& name);  // writes overtone.ini and reloads
void SetIniValue(const std::wstring& key, const std::wstring& value);  // other overtone.ini settings
void RequestDetach();                           // same as `overtone detach`
bool Preview();                                 // preview mode: account name and picture hidden
bool AutoStart();                               // load Overtone whenever Apple Music opens
void SetAutoStart(bool on);
void SetPreview(bool on);                        // for clean screenshots; not saved

}  // namespace ot::core

// Everything here runs on the UI thread that owns the elements involved, and never throws.
namespace ot::ui {

// Theme values written as functions: acrylic(...), linear(...), radial(...).
bool IsFunctionValue(const std::wstring& value);
// keepAlive receives an owned reference: the caller must hold it, or the object dies and `out` goes stale.
bool MakeFunctionValue(const std::wstring& expr, InstanceHandle& out, IInspectable** keepAlive);

// Tree notifications. OnElement returns true when the element matters to the UI layer.
bool OnElement(InstanceHandle h, const std::wstring& type, const std::wstring& name);
void OnElementRemoved(InstanceHandle h);
bool LostItsRow(IInspectable* element);  // a list row's inner part whose row is gone: must not be touched

// Window-level parts of a theme (backdrop) and Overtone's own UI (the Themes button).
void ApplyTheme(const Theme& theme);

// Undo everything the UI layer did on this thread: remove the button, restore the backdrop.
void StopArtwork();  // drops the artwork() brushes and their covers
void Eject();

// Open the Themes page (no-op on threads without Apple Music's sidebar).
void OpenThemesPage();

// Short description for tree dumps: TextBlock text, FontIcon glyph, nav item label.
std::wstring Describe(InstanceHandle h, const std::wstring& type);

}  // namespace ot::ui

// Apple Music player features (player.cpp); UI thread only, no-ops elsewhere.
namespace ot::player {
void LogState();            // player and queue state, for `overtone selftest`
void ToggleSmartShuffle();  // `overtone smartshuffle`
}  // namespace ot::player
