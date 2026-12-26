// The music visualizer on screen: behind the player bar's controls, and in its own small window that stays on top.
// Both share one style and one set of colours. All functions run on Apple Music's UI thread and never throw.
#pragma once
#include "pch.h"

namespace ot::vizview {

// `inBar` is any element inside Apple's player bar.
void Attach(const winrt::Microsoft::UI::Xaml::FrameworkElement& inBar);
void Detach();
void MainWindowClosing();  // our window must close first, or Apple Music could never quit
void SongChanged();        // for the album colours
void SetTheme(winrt::Windows::UI::Color accent, const winrt::Microsoft::UI::Xaml::Media::Brush& background);  // null: plain glass

bool Bar();
void SetBar(bool on);
bool Floating();
void SetFloating(bool on);
std::wstring Style();  // tags from vizlook.h
void SetStyle(const std::wstring& tag);
std::wstring Colors();
void SetColors(const std::wstring& tag);

}  // namespace ot::vizview
