// The music visualizer's ears: listens to what Apple Music is playing (Windows' own per-app loopback capture) and
// turns it into bar heights. Nothing is stored or sent anywhere; only the last moment of sound is kept in memory.
#pragma once
#include <windows.h>

#include <array>

namespace ot::viz {

constexpr int kBars = 48;  // 40 Hz to 16 kHz, evenly spaced by ear
using Bars = std::array<float, kBars>;

void Start(DWORD pid = 0);  // the process to listen to; 0: Apple Music's audio service, once it runs
void Stop();
Bars Read();  // 0..1 each; all 0 in silence. Any thread.
bool SelfCheck();

}  // namespace ot::viz
