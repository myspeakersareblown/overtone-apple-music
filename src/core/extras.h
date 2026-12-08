// Extra features on Apple Music's player: floating lyrics and an equalizer that follows each song's genre.
// All functions run on Apple Music's UI thread and never throw.
#pragma once
#include "pch.h"

namespace ot::extras {

void Attach();  // reads the saved settings and starts what is switched on
void Detach();  // closes the lyrics window and puts the user's equalizer preset back

// A small always-on-top window with the current lyric line (and the next, dimmed), in time with the song.
bool FloatingLyrics();
void SetFloatingLyrics(bool on);
// The active theme's colours for that window (null: plain frosted glass, white text). Kept for when it opens.
void SetLyricsLook(const winrt::Microsoft::UI::Xaml::Media::Brush& background, const winrt::Microsoft::UI::Xaml::Media::Brush& text);

// Switches Apple Music's equalizer to the preset named after the song's genre (Hip-Hop, Rock, Jazz...).
bool GenreEq();
void SetGenreEq(bool on);

// Pure helper, checked by `overtone selftest`: which preset name a genre maps to ("" = none).
std::wstring PresetForGenre(const std::wstring& genre);
bool SelfCheck();

}  // namespace ot::extras
