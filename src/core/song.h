// Things about the song that is playing: hears Apple Music's own change events, says why a song is stuck, the
// "This song" menu in the player bar, and the theme's colours moving behind the lyrics pane.
// All functions run on Apple Music's UI thread and never throw.
#pragma once
#include "pch.h"

namespace ot::song {

// `shuffle` is Apple's shuffle button; the menu goes to the end of the same panel.
void Attach(const winrt::Microsoft::UI::Xaml::FrameworkElement& shuffle, winrt::Microsoft::UI::WindowId mainWindow);
void Detach();

bool MovingColors();  // behind the lyrics / Playing Next pane; saved in overtone.ini as art-background
void SetMovingColors(bool on);
void SetTheme(winrt::Windows::UI::Color accent, winrt::Windows::UI::Color second);

bool SelfCheck();

}  // namespace ot::song
