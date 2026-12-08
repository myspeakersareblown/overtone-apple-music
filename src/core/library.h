// Read-only access to the songs in the user's Apple Music library, through Apple Music's own connection to
// its library engine (AMPLibraryAgent). Used by Smart Shuffle's library mix.
#pragma once
#include "pch.h"

#include <functional>

namespace ot::library {

struct Song {
    uint64_t pid = 0;  // the library's persistent id
    std::wstring title, artist, album, genre;
};

// Starts watching for Apple Music's library connection; it is picked up the next time Apple Music asks its
// engine for anything (usually within seconds). Call on attach; Disconnect() on detach.
void Connect();
void Disconnect();
bool Connected();

// Fetches every song in the library. `done` runs on an arbitrary thread with the list (empty on failure).
// propsSetting 0 (the default) asks for song ids only. Apple's library service sends each song's details once
// per connection, and this is Apple Music's own connection: details fetched here never reach Apple Music's
// lists, which then show no rows. Ids alone leave its lists intact.
void FetchSongs(std::function<void(std::vector<Song>)> done, int64_t propsSetting = 0);

// What Apple's player takes to queue a library song.
winrt::AMP::Services::CommonModels::ContentDescriptor SongDescriptor(uint64_t pid);

// Checks the parts that can be checked without Apple Music: the record parser and the descriptor text.
bool SelfCheck();

}  // namespace ot::library
