#include "face.h"

#include "display.h"
#include "pins.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

constexpr uint16_t kBg = 0;  // filled properly in FaceDraw
FaceMood g_mood = FaceMood::kWarming;
float g_dim = 1.f;

uint16_t C(uint8_t r, uint8_t g, uint8_t b) { return Rgb(r, g, b); }

void Plot(int x, int y, uint16_t c) { DisplayPixel(x, y, c); }

void FillCircle(int cx, int cy, int r, uint16_t c) {
    for (int y = -r; y <= r; ++y) {
        int span = static_cast<int>(std::sqrt(static_cast<float>(r * r - y * y)));
        DisplayFillRect(cx - span, cy + y, span * 2 + 1, 1, c);
    }
}

void Ring(int cx, int cy, int r, uint16_t c) {
    for (int a = 0; a < 360; a += 4) {
        float rad = a * 3.1415926f / 180.f;
        Plot(cx + static_cast<int>(std::cos(rad) * r), cy + static_cast<int>(std::sin(rad) * r), c);
        Plot(cx + static_cast<int>(std::cos(rad) * (r - 1)),
             cy + static_cast<int>(std::sin(rad) * (r - 1)), c);
    }
}

void Line(int x0, int y0, int x1, int y1, uint16_t c) {
    int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (true) {
        Plot(x0, y0, c);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

// 6E5 magic eye: glowing green fan with a dark shadow wedge. The wedge closes
// as the "signal" rises. This is not a pupil.
void DrawMagicEye(int cx, int cy, int r, float open, float glow) {
    uint8_t g = static_cast<uint8_t>(90 + glow * 140);
    FillCircle(cx, cy, r + 2, C(40, 28, 16));
    Ring(cx, cy, r + 2, C(180, 140, 60));
    FillCircle(cx, cy, r, C(10, static_cast<uint8_t>(g / 3), 12));

    // Fan: bright green except inside the shadow wedge, which points upward.
    float half = 0.15f + (1.f - open) * 1.15f;  // radians, wider when closed/dim
    for (int y = -r; y <= r; ++y) {
        for (int x = -r; x <= r; ++x) {
            if (x * x + y * y > r * r) {
                continue;
            }
            float ang = std::atan2(static_cast<float>(x), static_cast<float>(-y));
            bool shadow = std::fabs(ang) < half && y < r / 3;
            if (shadow) {
                Plot(cx + x, cy + y, C(4, 18, 8));
            } else {
                uint8_t bright = static_cast<uint8_t>(40 + glow * 180);
                // Slight radial falloff so the fan reads as a tube, not a disk.
                float dist = std::sqrt(static_cast<float>(x * x + y * y)) / r;
                uint8_t gg = static_cast<uint8_t>(bright * (1.05f - dist * 0.35f));
                Plot(cx + x, cy + y, C(20, gg, 30));
            }
        }
    }
    // Heater glow at the center.
    FillCircle(cx, cy, 2, C(180, 255, 140));
}

void DrawTube(int x, int y, int h, float bright, bool popped, uint32_t t) {
    uint16_t glass = C(60, 40, 28);
    uint16_t glow = C(static_cast<uint8_t>(80 + bright * 160),
                      static_cast<uint8_t>(30 + bright * 70), 8);
    DisplayFillRect(x, y, 14, h, glass);
    DisplayFillRect(x + 2, y + 2, 10, h - 4, C(20, 10, 6));
    if (!popped) {
        int gh = static_cast<int>((h - 8) * (0.35f + bright * 0.65f));
        DisplayFillRect(x + 4, y + h - 4 - gh, 6, gh, glow);
        // Filament.
        Line(x + 7, y + h - 6, x + 7, y + 6, C(255, 200, 80));
    } else {
        DisplayFillRect(x + 3, y + 4, 8, h - 8, C(30, 24, 20));
        // Spark and smoke.
        int spark = (t / 80) % 3;
        Plot(x + 6 + spark, y - 2, C(255, 240, 160));
        Plot(x + 4, y - 4, C(255, 120, 40));
        FillCircle(x + 8, y - 8 - static_cast<int>((t / 60) % 6), 2, C(70, 70, 70));
        FillCircle(x + 4, y - 12 - static_cast<int>((t / 90) % 5), 2, C(50, 50, 50));
    }
    DisplayFillRect(x + 1, y + h, 12, 3, C(90, 90, 90));
}

void DrawKnob(int cx, int cy, float angle, int drop) {
    int y = cy + drop;
    FillCircle(cx, y, 7, C(70, 42, 24));
    Ring(cx, y, 7, C(160, 110, 50));
    int ix = cx + static_cast<int>(std::cos(angle) * 4);
    int iy = y + static_cast<int>(std::sin(angle) * 4);
    Line(cx, y, ix, iy, C(230, 200, 120));
    if (drop > 2) {
        // Motion ticks.
        Line(cx - 10, y - 2, cx - 8, y + 2, C(200, 200, 200));
        Line(cx + 10, y - 2, cx + 8, y + 2, C(200, 200, 200));
    }
}

void DrawMoustache(int cx, int cy, float wiggle) {
    uint16_t hair = C(28, 22, 18);
    int lift = static_cast<int>(wiggle * 2);
    // Left curl.
    for (int i = 0; i < 16; ++i) {
        int x = cx - 4 - i;
        int y = cy + static_cast<int>(std::sin(i * 0.45f) * 3) - (i > 10 ? (i - 10) : 0) + lift;
        Plot(x, y, hair);
        Plot(x, y + 1, hair);
        Plot(x, y - 1, C(50, 40, 32));
    }
    // Right curl.
    for (int i = 0; i < 16; ++i) {
        int x = cx + 4 + i;
        int y = cy + static_cast<int>(std::sin(i * 0.45f) * 3) - (i > 10 ? (i - 10) : 0) - lift;
        Plot(x, y, hair);
        Plot(x, y + 1, hair);
        Plot(x, y - 1, C(50, 40, 32));
    }
}

void DrawCone(int cx, int cy, int r, float open) {
    FillCircle(cx, cy, r + 3, C(50, 36, 22));
    Ring(cx, cy, r + 3, C(120, 90, 40));
    // Paper cone rings. The mouth opens by stretching the inner rings.
    int inner = 4 + static_cast<int>(open * 8);
    for (int rr = r; rr >= inner; rr -= 3) {
        uint8_t shade = static_cast<uint8_t>(150 - (r - rr) * 3);
        Ring(cx, cy, rr, C(shade, static_cast<uint8_t>(shade - 30), 70));
    }
    FillCircle(cx, cy, inner, C(30, 22, 16));
    FillCircle(cx, cy, 2 + static_cast<int>(open * 2), C(18, 12, 8));
}

void DrawDial(int x, int y, int h, float needle, float jitter, bool hopped) {
    DisplayFillRect(x, y, 12, h, C(40, 22, 8));
    DisplayFillRect(x + 1, y + 1, 10, h - 2, C(90, 48, 10));
    for (int i = 0; i <= 8; ++i) {
        int ty = y + 3 + i * (h - 6) / 8;
        DisplayFillRect(x + 2, ty, (i % 2 == 0) ? 5 : 3, 1, C(230, 170, 60));
    }
    int ny = y + 3 + static_cast<int>((1.f - needle) * (h - 8));
    int nx = x - 2 + static_cast<int>(jitter);
    if (hopped) {
        ny -= 6;
        nx += 4;
    }
    DisplayFillRect(nx, ny, 16, 2, C(210, 30, 24));
}

void DrawWires(uint32_t t) {
    uint16_t wire = C(40, 40, 36);
    for (int i = 0; i < 5; ++i) {
        int x = 28 + i * 16;
        int sway = static_cast<int>(std::sin((t / 180.f) + i) * 3);
        Line(x, 8, x + sway, 0, wire);
        Line(x + sway, 0, x + sway + 3, 4, C(90, 30, 20));
    }
}

}  // namespace

void FaceSetMood(FaceMood mood) { g_mood = mood; }

FaceMood FaceMoodFromName(const char* name) {
    if (name == nullptr) {
        return FaceMood::kIdle;
    }
    if (!strcmp(name, "warming") || !strcmp(name, "warming_up")) return FaceMood::kWarming;
    if (!strcmp(name, "listening")) return FaceMood::kListening;
    if (!strcmp(name, "thinking")) return FaceMood::kThinking;
    if (!strcmp(name, "talking") || !strcmp(name, "speaking")) return FaceMood::kTalking;
    if (!strcmp(name, "surprised")) return FaceMood::kSurprised;
    if (!strcmp(name, "annoyed")) return FaceMood::kAnnoyed;
    if (!strcmp(name, "fed_up") || !strcmp(name, "fedup")) return FaceMood::kFedUp;
    if (!strcmp(name, "happy")) return FaceMood::kHappy;
    if (!strcmp(name, "error")) return FaceMood::kError;
    return FaceMood::kIdle;
}

const char* FaceMoodName(FaceMood mood) {
    switch (mood) {
        case FaceMood::kWarming: return "warming";
        case FaceMood::kIdle: return "idle";
        case FaceMood::kListening: return "listening";
        case FaceMood::kThinking: return "thinking";
        case FaceMood::kTalking: return "talking";
        case FaceMood::kSurprised: return "surprised";
        case FaceMood::kAnnoyed: return "annoyed";
        case FaceMood::kFedUp: return "fed_up";
        case FaceMood::kHappy: return "happy";
        case FaceMood::kError: return "error";
    }
    return "idle";
}

void FaceDrawBanner(const char* line) {
    if (line == nullptr) {
        return;
    }
    DisplayFillRect(0, 118, 128, 10, C(20, 12, 6));
    int w = DisplayTextWidth(line, 1);
    int x = (128 - w) / 2;
    if (x < 1) {
        x = 1;
    }
    DisplayText(x, 119, line, C(240, 180, 70), 1);
}

void FaceSetDim(float dim) {
    if (dim < 0.2f) {
        dim = 0.2f;
    }
    if (dim > 1.f) {
        dim = 1.f;
    }
    g_dim = dim;
}

void FaceDraw(FaceMood mood, float audio_level, uint32_t t_ms, int battery_percent) {
    g_mood = mood;
    if (audio_level < 0) audio_level = 0;
    if (audio_level > 1) audio_level = 1;

    DisplayClear(C(18, 12, 8));
    // Bench grain.
    for (int y = 112; y < 128; ++y) {
        DisplayFillRect(0, y, 128, 1, C(42 + (y % 3) * 4, 28, 16));
    }

    // Chassis.
    DisplayFillRect(6, 10, 116, 100, C(78, 84, 88));
    DisplayFillRect(8, 12, 112, 96, C(62, 68, 72));
    // Torn corner.
    for (int i = 0; i < 10; ++i) {
        DisplayFillRect(112 + (i % 3), 12 + i, 8, 1, C(18, 12, 8));
    }

    float tube = 0.45f;
    float eye_open = 0.35f;
    float eye_glow = 0.55f;
    float needle = 0.45f;
    float mouth = 0.08f;
    switch (mood) {
        case FaceMood::kWarming:
            tube = 0.25f + 0.2f * (0.5f + 0.5f * std::sin(t_ms / 400.f));
            eye_glow = 0.25f + 0.2f * std::sin(t_ms / 300.f);
            eye_open = 0.15f;
            needle = 0.2f;
            break;
        case FaceMood::kIdle:
            tube = 0.55f;
            eye_open = 0.4f + 0.05f * std::sin(t_ms / 700.f);
            needle = 0.4f;
            break;
        case FaceMood::kListening:
            tube = 0.7f;
            eye_open = 0.75f;
            eye_glow = 0.85f;
            needle = 0.7f;
            break;
        case FaceMood::kThinking:
            tube = 0.5f;
            eye_open = 0.3f + 0.2f * std::sin(t_ms / 180.f);
            needle = 0.55f + 0.1f * std::sin(t_ms / 220.f);
            break;
        case FaceMood::kTalking:
            tube = 0.8f;
            eye_open = 0.55f + audio_level * 0.4f;
            eye_glow = 0.9f;
            needle = 0.5f + audio_level * 0.3f;
            mouth = 0.15f + audio_level * 0.85f;
            break;
        case FaceMood::kSurprised:
            tube = 0.95f;
            eye_open = 1.f;
            eye_glow = 1.f;
            needle = 0.9f;
            mouth = 0.7f;
            break;
        case FaceMood::kAnnoyed:
            tube = 0.4f;
            eye_open = 0.2f;
            needle = 0.25f;
            mouth = 0.05f;
            break;
        case FaceMood::kFedUp:
            tube = 0.3f;
            eye_open = 0.1f;
            eye_glow = 0.35f;
            needle = 0.1f;
            break;
        case FaceMood::kHappy:
            tube = 0.85f;
            eye_open = 0.8f;
            eye_glow = 0.95f;
            needle = 0.75f;
            mouth = 0.25f + audio_level * 0.4f;
            break;
        case FaceMood::kError:
            tube = 0.15f;
            eye_open = 0.05f;
            eye_glow = 0.15f;
            needle = 0.05f;
            break;
    }

    tube *= g_dim;
    if (battery_percent >= 0 && battery_percent < 30) {
        // Below about 30% the heaters sag. Empty is a faint glow, not a black tube.
        float sag = 0.28f + 0.72f * (static_cast<float>(battery_percent) / 30.f);
        tube *= sag;
    }

    bool pop_right = mood == FaceMood::kError;
    DrawTube(16, 16, 30, tube, false, t_ms);
    DrawTube(78, 16, 30, tube, pop_right, t_ms);

    DrawMagicEye(56, 32, 14, eye_open, eye_glow);

    float jitter = 0;
    bool hopped = false;
    if (mood == FaceMood::kSurprised) {
        uint32_t phase = t_ms % 1400;
        if (phase < 700) {
            jitter = std::sin(t_ms / 30.f) * 3.f;
            hopped = phase > 250;
        }
    }
    DrawDial(108, 40, 52, needle, jitter, hopped);
    if (battery_percent >= 0) {
        if (battery_percent > 100) {
            battery_percent = 100;
        }
        char station[8];
        snprintf(station, sizeof(station), "%d", battery_percent);
        int tw = DisplayTextWidth(station, 1);
        int ny = 40 + 3 + static_cast<int>((1.f - needle) * (52 - 8));
        int tx = 108 - tw - 2;
        if (tx < 86) {
            tx = 86;
        }
        int ty = ny - 8;
        if (ty < 42) {
            ty = 42;
        }
        if (ty > 84) {
            ty = 84;
        }
        DisplayText(tx, ty, station, C(240, 180, 70), 1);
    }

    DrawCone(56, 78, 22, mouth);
    DrawMoustache(56, 58, mood == FaceMood::kTalking ? audio_level : 0.15f * std::sin(t_ms / 500.f));

    float spin = t_ms / 200.f;
    int drop_l = 0;
    int drop_r = 0;
    if (mood == FaceMood::kSurprised && (t_ms % 2000) > 900) {
        drop_r = 10;
        spin *= 2.f;
    }
    if (mood == FaceMood::kFedUp) {
        drop_l = 8;
    }
    DrawKnob(18, 100, spin, drop_l);
    DrawKnob(100, 100, -spin * 0.7f, drop_r);

    if (mood == FaceMood::kFedUp) {
        DrawWires(t_ms);
    }

    // Screw heads.
    Plot(12, 16, C(180, 180, 170));
    Plot(116, 104, C(180, 180, 170));
}

void FaceDrawGuest(const char* name, uint8_t hue, float audio_level, uint32_t t_ms) {
    if (audio_level < 0) audio_level = 0;
    if (audio_level > 1) audio_level = 1;
    DisplayClear(C(12, 10, 8));
    uint8_t r = static_cast<uint8_t>(40 + hue);
    uint8_t g = static_cast<uint8_t>(80 + (hue / 2));
    uint8_t b = static_cast<uint8_t>(70 + (180 - hue) / 2);
    FillCircle(64, 58, 40, C(r, g, b));
    Ring(64, 58, 40, C(220, 190, 120));
    // Simple eyes.
    int blink = ((t_ms / 200) % 20 == 0) ? 1 : 4;
    DisplayFillRect(46, 48, 8, blink, C(20, 16, 12));
    DisplayFillRect(74, 48, 8, blink, C(20, 16, 12));
    int mouth = 4 + static_cast<int>(audio_level * 10);
    DisplayFillRect(52, 74, 24, mouth, C(30, 18, 14));
    if (name) {
        int w = DisplayTextWidth(name, 1);
        DisplayText((128 - w) / 2, 108, name, C(230, 190, 90), 1);
    }
}

void FaceDrawHandoff(uint32_t t_ms) {
    DisplayClear(C(8, 8, 8));
    // Static.
    uint32_t seed = t_ms * 1103515245u + 12345u;
    for (int i = 0; i < 180; ++i) {
        seed = seed * 1664525u + 1013904223u;
        int x = seed % 128;
        int y = (seed >> 8) % 128;
        uint8_t v = 40 + (seed >> 16) % 160;
        Plot(x, y, C(v, v, v));
    }
    // Sweeping dial.
    int cx = 64, cy = 64, r = 36;
    Ring(cx, cy, r, C(220, 150, 40));
    float ang = (t_ms % 1200) / 1200.f * 3.1415926f - 3.1415926f;
    int x = cx + static_cast<int>(std::cos(ang) * (r - 4));
    int y = cy + static_cast<int>(std::sin(ang) * (r - 4));
    Line(cx, cy, x, y, C(230, 40, 30));
    DisplayText(28, 108, "TUNING", C(240, 180, 70), 1);
}
