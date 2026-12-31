#pragma once

#include <cstdint>

enum class FaceMood {
    kWarming,
    kIdle,
    kListening,
    kThinking,
    kTalking,
    kSurprised,
    kAnnoyed,
    kFedUp,
    kHappy,
    kError,
};

void FaceSetMood(FaceMood mood);
FaceMood FaceMoodFromName(const char* name);
const char* FaceMoodName(FaceMood mood);

// audio_level is 0..1 from the Gemini downlink. t_ms is a free-running clock.
void FaceDraw(FaceMood mood, float audio_level, uint32_t t_ms);

// Overlay helpers used by cards, menu, and the setup screen.
void FaceDrawBanner(const char* line);
