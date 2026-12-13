// Extra features on Apple Music's player: floating lyrics and an equalizer that follows each song's genre.
// All functions run on Apple Music's UI thread and never throw.
#pragma once
#include "pch.h"

namespace ot::extras {

// Reads the saved settings and starts what is switched on. `mainWindow` is Apple Music's window: the lyrics
// window closes with it, or Apple Music could never quit (a WinUI app runs until its last window closes).
void Attach(winrt::Microsoft::UI::WindowId mainWindow);
void Detach();  // closes the lyrics window and puts the user's equalizer preset back

// A small always-on-top window with the current lyric line (and the next, dimmed), in time with the song.
bool FloatingLyrics();
void SetFloatingLyrics(bool on);
// The active theme's colours for that window (null: plain frosted glass, white text). Kept for when it opens.
void SetLyricsLook(const winrt::Microsoft::UI::Xaml::Media::Brush& background, const winrt::Microsoft::UI::Xaml::Media::Brush& text);

// Switches Apple Music's equalizer to the preset named after the song's genre (Hip-Hop, Rock, Jazz...).
// Shows the song playing as your Discord status ("Listening to ..."); off by default.
bool Discord();
void SetDiscord(bool on);

bool GenreEq();
void SetGenreEq(bool on);

// Overtone's own EQ presets (Super Bass, V-Shape, Warm, Vocal), built from Apple's built-ins. "" = off.
// Exclusive with the genre EQ: setting one clears the other.
std::wstring CustomEq();
void SetCustomEq(const std::wstring& which);

// Pure helper, checked by `overtone selftest`: which preset name a genre maps to ("" = none).
std::wstring PresetForGenre(const std::wstring& genre);
bool SelfCheck();

}  // namespace ot::extras
