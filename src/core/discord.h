// Discord status ("Listening to ..."): the song playing, sent to the Discord desktop app over its local pipe.
// All calls return at once; the pipe is only ever touched on a background thread of its own.
#pragma once
#include <cstdint>
#include <string>

namespace ot::discord {

// The song to show; an empty title clears the status (paused, stopped, or the feature switched off).
// `catalogId`: Apple's id for the exact song (its cover is the one Apple Music shows); "" if it has none.
void Show(const std::wstring& title, const std::wstring& artist, const std::wstring& album, const std::wstring& catalogId,
          int64_t positionMs, int64_t durationMs);
void Clear();

// Pure helpers, checked by `overtone selftest`.
std::string Json(const std::wstring& text);  // a JSON string literal, UTF-8
std::wstring Widen(const std::string& ascii);
bool SelfCheck();

}  // namespace ot::discord
