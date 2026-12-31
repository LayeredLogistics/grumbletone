#pragma once

#include <cstddef>
#include <cstdint>

// Local WakeNet gate for bench mode. Safe to call when the feature is compiled out.
bool WakeWordInit();
bool WakeWordReady();
const char* WakeWordPhrase();

// Feed 16 kHz mono PCM. Returns true once when the wake word is detected.
bool WakeWordFeed(const int16_t* samples, int count);

void WakeWordReset();
