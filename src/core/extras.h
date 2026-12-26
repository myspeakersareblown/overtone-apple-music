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

// Overtone's own 10-band equalizer. What is on: "" = off, "superbass"/"vshape"/"warm"/"vocal" = built in,
// "user:Name" = saved by the user, "custom" = the sliders as they are. Exclusive with the genre EQ.
std::wstring CustomEq();
void SetCustomEq(const std::wstring& which);
constexpr double kEqMax = 12.0;              // dB, up and down
using EqLevels = std::array<double, 11>;     // dB: the preamp, then 32 64 125 250 500 1K 2K 4K 8K 16K Hz
EqLevels Eq();
void SetEq(const EqLevels& levels);          // turns the equalizer on as "custom"
bool EqBypass();                             // hear the song without it for a moment; not saved
void SetEqBypass(bool on);
std::vector<std::wstring> SavedEqs();
bool SaveEq(const std::wstring& name);       // the current levels, under that name; false: no usable name
void DeleteEq();                             // the saved preset that is on

void SongChanged();  // Apple Music announced a change: look now instead of at the next tick
// A .lrc file of the timed lines in Apple's lyrics; "" when there are none. Title and artist may be empty.
std::wstring LyricsFile(const std::wstring& ttml, const std::wstring& title, const std::wstring& artist);

// Pure helper, checked by `overtone selftest`: which preset name a genre maps to ("" = none).
std::wstring PresetForGenre(const std::wstring& genre);
bool SelfCheck();
void LogEq();  // the levels Apple Music has stored, for `overtone selftest`

}  // namespace ot::extras
