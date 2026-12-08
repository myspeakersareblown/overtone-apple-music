// Playback features built on Apple Music's own player: Smart Shuffle, sleep timer, playback speed.
// All functions run on Apple Music's UI thread and never throw.
#pragma once
#include "pch.h"

namespace ot::ui {
winrt::Microsoft::UI::Xaml::FrameworkElement FindNamed(const winrt::Microsoft::UI::Xaml::DependencyObject& root,
                                                       const wchar_t* name, int depth = 0);
bool ParseColor(const std::wstring& raw, winrt::Windows::UI::Color& c);  // #RRGGBB, #AARRGGBB, transparent
}

namespace ot::player {

// Adds the Smart Shuffle button left of Apple's shuffle button (no-op until the transport bar exists).
void Attach(const winrt::Microsoft::UI::Xaml::FrameworkElement& anyElementInWindow, const std::wstring& accent);

// Puts Apple Music back: Smart Shuffle off (its songs removed, Autoplay and shuffle restored), sleep timer
// cancelled, speed restored, button removed.
void Detach();

bool SmartShuffle();
void SetSmartShuffle(bool on);
// How often Smart Shuffle mixes in a library song (every n songs, 2-5) and whether it favours the artist
// that is playing. Saved in overtone.ini.
int SmartEvery();
void SetSmartEvery(int songs);
bool PreferArtist();
void SetPreferArtist(bool on);
void SetSleepTimer(int minutes);  // 0 = off
int SleepMinutes();
void SetSpeed(double rate);
double Speed();
std::wstring ArtworkUri();  // changes with the song; Apple-internal address, not loadable by WinUI
// The current cover at `size` pixels through Apple's own image loader; null when nothing is playing.
winrt::Microsoft::UI::Xaml::Media::ImageSource LargeArtwork(double size);

}  // namespace ot::player
