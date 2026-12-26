// Things about the song that is playing: hears Apple Music's own change events, says why a song is stuck, the
// "This song" menu in the player bar, and Apple's animated artwork behind the lyrics pane.
// All functions run on Apple Music's UI thread and never throw.
#pragma once
#include "pch.h"

namespace ot::song {

// `shuffle` is Apple's shuffle button; the menu goes to the end of the same panel.
void Attach(const winrt::Microsoft::UI::Xaml::FrameworkElement& shuffle, winrt::Microsoft::UI::WindowId mainWindow);
void Detach();

bool ArtBackground();  // Apple's moving artwork behind the lyrics / Playing Next pane; saved in overtone.ini
void SetArtBackground(bool on);

bool SelfCheck();

}  // namespace ot::song
