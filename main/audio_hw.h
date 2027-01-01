#pragma once

#include <cstddef>
#include <cstdint>

// Returns false if the codec or I2S path failed. Does not abort.
bool AudioHwInit();
bool AudioHwReady();
bool AudioHwAmpEnabled();
void AudioHwSetVolume(int volume);
// Blocking reads/writes of mono 24 kHz PCM. samples is the sample count.
int AudioHwRead(int16_t* dest, int samples);
int AudioHwWrite(const int16_t* data, int samples);
