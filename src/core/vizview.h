// The music visualizer's own small window, which stays on top. All functions run on Apple Music's UI thread and never throw.
#pragma once
#include "pch.h"

namespace ot::vizview {

// `inBar` is any element inside Apple's player bar: the album colours are read from the cover there.
void Attach(const winrt::Microsoft::UI::Xaml::FrameworkElement& inBar);
void Detach();
void MainWindowClosing();  // our window must close first, or Apple Music could never quit
void SongChanged();        // for the album colours
void SetTheme(winrt::Windows::UI::Color accent, const winrt::Microsoft::UI::Xaml::Media::Brush& background);  // null: plain glass

bool Floating();
void SetFloating(bool on);
std::wstring Style();  // tags from vizlook.h
void SetStyle(const std::wstring& tag);
std::wstring Colors();
void SetColors(const std::wstring& tag);

}  // namespace ot::vizview
