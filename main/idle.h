#pragma once

// Occasional idle antics. Returns a short banner, or empty when quiet.
// sound is set when a local synth should play: 1 snore, 2 tune, 3 grumble.
const char* IdlePoll(bool radio_idle, bool silent, int* sound);
