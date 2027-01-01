#include "face.h"

#include "display.h"
#include "face_art.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#endif

namespace {

constexpr int kW = 128;
constexpr int kH = 128;
constexpr int kEyeX = 63;
constexpr int kEyeY = 27;
constexpr int kNeedleX = 107;
constexpr int kNeedleW = 14;
constexpr int kNeedleH = 3;
constexpr int kNeedleRestY = 47;
constexpr int kKnobX = 6;
constexpr int kKnobY = 106;
constexpr int kKnobW = 18;
constexpr int kKnobH = 18;

FaceMood g_mood = FaceMood::kWarming;
float g_dim = 1.f;
constexpr size_t kFrameBytes = static_cast<size_t>(kW * kH) * sizeof(uint16_t);
uint16_t* g_frame = nullptr;
uint16_t* g_prev = nullptr;
uint16_t* g_tube_src = nullptr;
FaceMood g_prev_mood = FaceMood::kWarming;
uint32_t g_fade_ms = 0;
bool g_have_prev = false;

uint16_t g_knob[kKnobW * kKnobH];
uint8_t g_knob_mask[kKnobW * kKnobH];
uint16_t g_shaft[kKnobW * kKnobH];
uint8_t* g_tube_mask = nullptr;
bool g_sprites_ready = false;

void* FaceAlloc(size_t bytes) {
#if defined(ESP_PLATFORM)
    void* ptr = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ptr != nullptr) {
        return ptr;
    }
#endif
    return malloc(bytes);
}

bool EnsureFaceBuffers() {
    if (g_frame && g_prev && g_tube_src && g_tube_mask) {
        return true;
    }
    if (g_frame == nullptr) {
        g_frame = static_cast<uint16_t*>(FaceAlloc(kFrameBytes));
    }
    if (g_prev == nullptr) {
        g_prev = static_cast<uint16_t*>(FaceAlloc(kFrameBytes));
    }
    if (g_tube_src == nullptr) {
        g_tube_src = static_cast<uint16_t*>(FaceAlloc(kFrameBytes));
    }
    if (g_tube_mask == nullptr) {
        g_tube_mask = static_cast<uint8_t*>(FaceAlloc(static_cast<size_t>(kW * kH)));
    }
    return g_frame && g_prev && g_tube_src && g_tube_mask;
}

// Tube windows measured from the Direction A art. The old right-tube rect
// started at x=74, which cut through the eye, and ended at x=100, which sliced
// the outer glass. Inclusive art bounds are left x=1..47 y=12..61 and right
// x=79..106 y=11..56. Windows below are x, y, w, h with an exclusive end.
struct TubeWin {
    int x;
    int y;
    int w;
    int h;
};
constexpr TubeWin kLeftTube{1, 12, 47, 50};
constexpr TubeWin kRightTube{79, 10, 28, 48};

bool g_gag = false;
uint32_t g_gag_t0 = 0;
bool g_gag_armed = false;

float g_batt_smooth = -1.f;
int g_batt_shown = -1;
uint32_t g_batt_shown_ms = 0;
bool g_batt_have_stamp = false;

uint16_t Rgb565(uint8_t r, uint8_t g, uint8_t b) { return Rgb(r, g, b); }

void Unpack(uint16_t c, int* r, int* g, int* b) {
    *r = (c >> 11) & 31;
    *g = (c >> 5) & 63;
    *b = c & 31;
}

uint16_t Pack(int r, int g, int b) {
    if (r < 0) r = 0;
    if (g < 0) g = 0;
    if (b < 0) b = 0;
    if (r > 31) r = 31;
    if (g > 63) g = 63;
    if (b > 31) b = 31;
    return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

uint16_t Scale(uint16_t c, float s) {
    int r, g, b;
    Unpack(c, &r, &g, &b);
    return Pack(static_cast<int>(r * s), static_cast<int>(g * s), static_cast<int>(b * s));
}

uint16_t Blend(uint16_t a, uint16_t b, float t) {
    int ar, ag, ab, br, bg, bb;
    Unpack(a, &ar, &ag, &ab);
    Unpack(b, &br, &bg, &bb);
    return Pack(static_cast<int>(ar + (br - ar) * t), static_cast<int>(ag + (bg - ag) * t),
                static_cast<int>(ab + (bb - ab) * t));
}

void Plot(int x, int y, uint16_t c) {
    if ((unsigned)x < kW && (unsigned)y < kH) {
        g_frame[y * kW + x] = c;
    }
}

uint16_t Peek(int x, int y) {
    if ((unsigned)x >= kW || (unsigned)y >= kH) {
        return 0;
    }
    return g_frame[y * kW + x];
}

const uint16_t* FrameFor(FaceMood mood) {
    switch (mood) {
        case FaceMood::kTalking:
        case FaceMood::kHappy:
            return kFaceTalking;
        case FaceMood::kSurprised:
            return kFaceSurprised;
        case FaceMood::kFedUp:
            return kFaceFedUp;
        case FaceMood::kError:
            return kFaceError;
        default:
            return kFaceNeutral;
    }
}

void PrepareSprites() {
    if (!EnsureFaceBuffers()) {
        return;
    }
    if (g_sprites_ready) {
        return;
    }
    const uint16_t* base = kFaceNeutral;
    uint16_t chassis = base[108 * kW + 2];
    for (int y = 0; y < kKnobH; ++y) {
        for (int x = 0; x < kKnobW; ++x) {
            int sx = kKnobX + x;
            int sy = kKnobY + y;
            uint16_t c = (sy < kH) ? base[sy * kW + sx] : chassis;
            g_knob[y * kKnobW + x] = c;
            int dx = x - 9;
            int dy = y - 8;
            bool knob = dx * dx + dy * dy <= 64;
            g_knob_mask[y * kKnobW + x] = knob ? 1 : 0;
            g_shaft[y * kKnobW + x] = knob ? chassis : c;
        }
    }
    // Bare shaft: a small dark post in the middle of the cleared knob.
    for (int y = 7; y <= 11; ++y) {
        for (int x = 7; x <= 10; ++x) {
            g_shaft[y * kKnobW + x] = Rgb565(28, 24, 20);
        }
    }
    // Glow mask comes from the neutral art so every mood flickers the same glass.
    // Eye pixels stay out of the mask: the brass ring is warm and must not pulse
    // with the tubes.
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            uint16_t c = base[y * kW + x];
            int r, g, b;
            Unpack(c, &r, &g, &b);
            int dx = x - kEyeX;
            int dy = y - kEyeY;
            bool eye = dx * dx + dy * dy <= 20 * 20;
            bool warm = r > 10 && r > b + 3 && r + 2 >= g;
            g_tube_mask[y * kW + x] = (!eye && warm) ? 1 : 0;
        }
    }
    g_sprites_ready = true;
}

void FlickerTubeWin(const TubeWin& win, float level, const uint16_t* source) {
    int x0 = win.x < 0 ? 0 : win.x;
    int y0 = win.y < 0 ? 0 : win.y;
    int x1 = win.x + win.w;
    int y1 = win.y + win.h;
    if (x1 > kW) x1 = kW;
    if (y1 > kH) y1 = kH;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            int i = y * kW + x;
            // Restore this window from the current frame source, then glow only
            // the masked glass. Unmasked chassis pixels stay as restored.
            uint16_t src = source[i];
            g_frame[i] = src;
            if (g_tube_mask[i]) {
                g_frame[i] = Scale(src, level);
            }
        }
    }
}

void DrawEye(FaceMood mood, float audio_level, uint32_t t_ms) {
    float glow = 0.62f;
    float open = 0.55f;
    switch (mood) {
        case FaceMood::kWarming:
            glow = 0.28f + 0.18f * (0.5f + 0.5f * std::sin(t_ms / 280.f));
            open = 0.25f;
            break;
        case FaceMood::kIdle:
            glow = 0.58f + 0.12f * std::sin(t_ms / 640.f);
            open = 0.48f + 0.06f * std::sin(t_ms / 900.f);
            break;
        case FaceMood::kListening:
            glow = 0.95f;
            open = 0.82f;
            break;
        case FaceMood::kThinking:
            glow = 0.7f;
            open = 0.35f + 0.25f * std::sin(t_ms / 160.f);
            break;
        case FaceMood::kTalking:
        case FaceMood::kHappy:
            glow = 0.9f;
            open = 0.6f + audio_level * 0.3f;
            break;
        case FaceMood::kSurprised:
            glow = 1.f;
            open = 1.f;
            break;
        case FaceMood::kAnnoyed:
            glow = 0.45f;
            open = 0.22f;
            break;
        case FaceMood::kFedUp:
            glow = 0.32f;
            open = 0.12f;
            break;
        case FaceMood::kError:
            glow = 0.18f;
            open = 0.08f;
            break;
    }
    // Idle blink: the shadow wedge snaps shut for a moment.
    if ((mood == FaceMood::kIdle || mood == FaceMood::kListening) && (t_ms % 4200) < 140) {
        open = 0.05f;
        glow *= 0.7f;
    }
    glow *= g_dim;

    const int outer = 17;
    const int inner = 12;
    for (int y = -outer; y <= outer; ++y) {
        for (int x = -outer; x <= outer; ++x) {
            int d2 = x * x + y * y;
            if (d2 > outer * outer) {
                continue;
            }
            int px = kEyeX + x;
            int py = kEyeY + y;
            if (d2 > inner * inner) {
                // Brass ring, cleaned up to a simple band.
                uint8_t shade = static_cast<uint8_t>(150 + (x + y) % 3 * 12);
                Plot(px, py, Rgb565(shade, static_cast<uint8_t>(shade * 0.72f), 48));
                continue;
            }
            float ang = std::atan2(static_cast<float>(x), static_cast<float>(-y));
            float half = 0.18f + (1.f - open) * 1.05f;
            bool shadow = std::fabs(ang) < half;
            if (shadow) {
                Plot(px, py, Rgb565(6, 22, 10));
            } else {
                float dist = std::sqrt(static_cast<float>(d2)) / inner;
                uint8_t gg = static_cast<uint8_t>((70 + glow * 170) * (1.08f - dist * 0.28f));
                Plot(px, py, Rgb565(18, gg, 28));
            }
        }
    }
    Plot(kEyeX, kEyeY, Rgb565(190, 255, 150));
    Plot(kEyeX + 1, kEyeY, Rgb565(160, 240, 120));
}

void FlickerTubes(FaceMood mood, uint32_t t_ms, int battery, const uint16_t* source) {
    float level = 1.f;
    if (mood == FaceMood::kWarming) {
        level = 0.55f + 0.2f * std::sin(t_ms / 180.f);
    } else if (mood == FaceMood::kIdle) {
        level = 0.92f + 0.08f * std::sin(t_ms / 220.f);
    } else if (mood == FaceMood::kError) {
        level = 0.45f;
    }
    int step = static_cast<int>(t_ms / 90) % 3;
    if (step == 0) level *= 0.86f;
    if (step == 2) level *= 1.05f;
    if (battery >= 0 && battery < 30) {
        level *= 0.35f + 0.65f * (battery / 30.f);
    }
    level *= g_dim;
    FlickerTubeWin(kLeftTube, level, source);
    FlickerTubeWin(kRightTube, level, source);
}

void DrawNeedle(FaceMood mood, float audio_level, uint32_t t_ms, const uint16_t* base) {
    int y = kNeedleRestY;
    int x = kNeedleX;
    switch (mood) {
        case FaceMood::kWarming:
            y = 62;
            break;
        case FaceMood::kListening:
            y = 34;
            break;
        case FaceMood::kThinking:
            y = 40 + static_cast<int>(std::sin(t_ms / 180.f) * 6);
            break;
        case FaceMood::kTalking:
            y = 44 - static_cast<int>(audio_level * 10);
            break;
        case FaceMood::kHappy:
            y = 32;
            break;
        case FaceMood::kSurprised: {
            uint32_t phase = t_ms % 1400;
            y = 28 + static_cast<int>(std::sin(t_ms / 28.f) * 4);
            if (phase > 280) {
                y -= 8;
                x += 5;
            }
            break;
        }
        case FaceMood::kAnnoyed:
            y = 58;
            break;
        case FaceMood::kFedUp:
            y = 66;
            break;
        case FaceMood::kError:
            y = 70;
            break;
        default:
            y = kNeedleRestY + static_cast<int>(std::sin(t_ms / 700.f) * 1.5f);
            break;
    }
    if (y < 22) y = 22;
    if (y > 72) y = 72;

    // Restore the dial from the base frame, then stamp the needle sprite.
    for (int yy = 20; yy <= 76; ++yy) {
        for (int xx = 104; xx <= 122; ++xx) {
            g_frame[yy * kW + xx] = base[yy * kW + xx];
        }
    }
    uint16_t needle = Rgb565(196, 48, 28);
    uint16_t hi = Rgb565(232, 92, 48);
    for (int i = 0; i < kNeedleW; ++i) {
        Plot(x + i, y, needle);
        Plot(x + i, y + 1, hi);
        Plot(x + i, y + 2, needle);
    }
}

void DrawBattery(int battery_percent, uint32_t t_ms) {
    if (battery_percent >= 0) {
        if (battery_percent > 100) battery_percent = 100;
        if (g_batt_smooth < 0) {
            g_batt_smooth = static_cast<float>(battery_percent);
        } else {
            g_batt_smooth = g_batt_smooth * 0.85f + battery_percent * 0.15f;
        }
        if (!g_batt_have_stamp || t_ms - g_batt_shown_ms >= 30000 || g_batt_shown < 0) {
            g_batt_shown = static_cast<int>(g_batt_smooth + 0.5f);
            g_batt_shown_ms = t_ms;
            g_batt_have_stamp = true;
        }
    }

    uint16_t chassis = Peek(100, 4);
    for (int y = 2; y <= 10; ++y) {
        for (int x = 104; x <= 124; ++x) {
            Plot(x, y, chassis);
        }
    }
    if (g_batt_shown < 0) {
        return;
    }
    static const uint8_t kDig[10][5] = {
        {0x7, 0x5, 0x5, 0x5, 0x7}, {0x2, 0x6, 0x2, 0x2, 0x7}, {0x7, 0x1, 0x7, 0x4, 0x7},
        {0x7, 0x1, 0x7, 0x1, 0x7}, {0x5, 0x5, 0x7, 0x1, 0x1}, {0x7, 0x4, 0x7, 0x1, 0x7},
        {0x7, 0x4, 0x7, 0x5, 0x7}, {0x7, 0x1, 0x1, 0x1, 0x1}, {0x7, 0x5, 0x7, 0x5, 0x7},
        {0x7, 0x5, 0x7, 0x1, 0x7},
    };
    int shown = g_batt_shown;
    if (shown < 0) shown = 0;
    if (shown > 100) shown = 100;
    char text[4];
    snprintf(text, sizeof(text), "%d", shown);
    int n = static_cast<int>(strlen(text));
    int x = 124 - n * 4;
    uint16_t amber = Rgb565(232, 168, 64);
    for (int i = 0; i < n; ++i) {
        const uint8_t* glyph = kDig[text[i] - '0'];
        for (int row = 0; row < 5; ++row) {
            for (int col = 0; col < 3; ++col) {
                if (glyph[row] & (1 << (2 - col))) {
                    Plot(x + col, 3 + row, amber);
                }
            }
        }
        x += 4;
    }
}

void TwitchMoustache(uint32_t t_ms, FaceMood mood) {
    bool twitch = mood == FaceMood::kTalking || ((t_ms / 1800) % 5 == 0 && (t_ms % 1800) < 160);
    if (!twitch) {
        return;
    }
    int shift = ((t_ms / 80) % 2) ? 1 : -1;
    uint16_t row[48];
    for (int y = 52; y <= 64; ++y) {
        for (int x = 0; x < 48; ++x) {
            row[x] = Peek(40 + x, y);
        }
        for (int x = 0; x < 48; ++x) {
            int sx = x - shift;
            if (sx < 0) sx = 0;
            if (sx > 47) sx = 47;
            Plot(40 + x, y, row[sx]);
        }
    }
}

void DrawSmoke(uint32_t t_ms) {
    int rise = static_cast<int>((t_ms / 70) % 16);
    for (int i = 0; i < 5; ++i) {
        int x = 86 + ((i * 3 + rise) % 7);
        int y = 18 - rise / 2 - i * 2;
        uint16_t smoke = Rgb565(static_cast<uint8_t>(90 - i * 8), static_cast<uint8_t>(86 - i * 8),
                                static_cast<uint8_t>(80 - i * 6));
        Plot(x, y, smoke);
        Plot(x + 1, y, smoke);
        Plot(x, y - 1, smoke);
    }
    int spark = static_cast<int>((t_ms / 50) % 4);
    Plot(88 + spark, 16, Rgb565(255, 230, 140));
    Plot(84, 14 - spark, Rgb565(255, 120, 40));
}

void DrawKnobGag(uint32_t t_ms, const uint16_t* base) {
    if (!g_gag) {
        return;
    }
    uint32_t dt = t_ms - g_gag_t0;
    // Restore the knob patch from the current frame's base first.
    for (int y = 0; y < kKnobH; ++y) {
        for (int x = 0; x < kKnobW; ++x) {
            int sx = kKnobX + x;
            int sy = kKnobY + y;
            if (sy < kH) {
                g_frame[sy * kW + sx] = base[sy * kW + sx];
            }
        }
    }

    int ox = 0;
    int oy = 0;
    bool gone = false;
    if (dt < 480) {
        oy = 0;
    } else if (dt < 800) {
        oy = -static_cast<int>((dt - 480) / 40);
    } else if (dt < 1400) {
        int bounce = static_cast<int>((dt - 800) / 50);
        oy = -8 + (bounce % 6);
        if (oy > 0) oy = 0;
    } else if (dt < 2800) {
        ox = static_cast<int>((dt - 1400) / 12);
        oy = -2 + static_cast<int>(std::sin((dt - 1400) / 40.f) * 2);
    } else if (dt < 5200) {
        gone = true;
    } else if (dt < 6400) {
        ox = 110 - static_cast<int>((dt - 5200) / 12);
        if (ox < 0) ox = 0;
    } else {
        g_gag = false;
        return;
    }

    for (int y = 0; y < kKnobH; ++y) {
        for (int x = 0; x < kKnobW; ++x) {
            if (!g_knob_mask[y * kKnobW + x]) {
                continue;
            }
            int sx = kKnobX + x;
            int sy = kKnobY + y;
            if ((unsigned)sx < kW && (unsigned)sy < kH) {
                Plot(sx, sy, g_shaft[y * kKnobW + x]);
            }
        }
    }
    if (gone) {
        return;
    }
    int spin = static_cast<int>(dt / 40) % 4;
    for (int y = 0; y < kKnobH; ++y) {
        for (int x = 0; x < kKnobW; ++x) {
            if (!g_knob_mask[y * kKnobW + x]) {
                continue;
            }
            int rx = x;
            int ry = y;
            if (spin == 1) {
                rx = kKnobW - 1 - y;
                ry = x;
            } else if (spin == 2) {
                rx = kKnobW - 1 - x;
                ry = kKnobH - 1 - y;
            } else if (spin == 3) {
                rx = y;
                ry = kKnobH - 1 - x;
            }
            if (rx < 0 || ry < 0 || rx >= kKnobW || ry >= kKnobH) {
                continue;
            }
            Plot(kKnobX + ox + rx, kKnobY + oy + ry, g_knob[y * kKnobW + x]);
        }
    }
}

void Present(int jolt_x, int jolt_y) {
    uint16_t* fb = DisplayFramebuffer();
    if (fb == nullptr) {
        return;
    }
    uint16_t edge = Rgb565(18, 16, 14);
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            int sx = x - jolt_x;
            int sy = y - jolt_y;
            uint16_t c = edge;
            if ((unsigned)sx < kW && (unsigned)sy < kH) {
                c = g_frame[sy * kW + sx];
            }
            fb[y * kW + x] = c;
        }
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
    DisplayFillRect(0, 118, 128, 10, Rgb(20, 12, 6));
    int w = DisplayTextWidth(line, 1);
    int x = (128 - w) / 2;
    if (x < 1) {
        x = 1;
    }
    DisplayText(x, 119, line, Rgb(240, 180, 70), 1);
}

void FaceSetDim(float dim) {
    if (dim < 0.2f) dim = 0.2f;
    if (dim > 1.f) dim = 1.f;
    g_dim = dim;
}

void FaceKickKnobGag() { g_gag_armed = true; }

void FaceDraw(FaceMood mood, float audio_level, uint32_t t_ms, int battery_percent) {
    g_mood = mood;
    if (audio_level < 0) audio_level = 0;
    if (audio_level > 1) audio_level = 1;
    if (!EnsureFaceBuffers()) {
        return;
    }
    PrepareSprites();

    const uint16_t* base = FrameFor(mood);
    if (!g_have_prev || mood != g_prev_mood) {
        if (g_have_prev) {
            memcpy(g_prev, g_frame, kFrameBytes);
            g_fade_ms = t_ms;
        }
        g_prev_mood = mood;
        g_have_prev = true;
    }

    memcpy(g_frame, base, kFrameBytes);
    if (g_fade_ms != 0 && t_ms - g_fade_ms < 180) {
        float t = (t_ms - g_fade_ms) / 180.f;
        for (int i = 0; i < kW * kH; ++i) {
            g_frame[i] = Blend(g_prev[i], base[i], t);
        }
    }

    // Tube restore uses this frame, after the mood fade and before the eye.
    // The eye is redrawn afterwards so a tube window cannot stamp over it.
    memcpy(g_tube_src, g_frame, kFrameBytes);
    FlickerTubes(mood, t_ms, battery_percent, g_tube_src);
    if (mood != FaceMood::kError) {
        DrawEye(mood, audio_level, t_ms);
    }
    DrawNeedle(mood, audio_level, t_ms, g_frame);
    DrawBattery(battery_percent, t_ms);
    TwitchMoustache(t_ms, mood);
    if (mood == FaceMood::kError) {
        DrawSmoke(t_ms);
    }

    if (g_gag_armed) {
        g_gag = true;
        g_gag_t0 = t_ms;
        g_gag_armed = false;
    }
    if (mood == FaceMood::kIdle || mood == FaceMood::kHappy) {
        DrawKnobGag(t_ms, base);
    }

    int jolt_x = 0;
    int jolt_y = 0;
    if (mood == FaceMood::kSurprised || mood == FaceMood::kError) {
        uint32_t phase = t_ms % 900;
        if (phase < 180) {
            jolt_x = (phase / 30) % 2 ? 2 : -2;
            jolt_y = (phase / 40) % 2 ? 1 : -1;
        }
    }
    Present(jolt_x, jolt_y);
}

void FaceDrawGuest(const char* name, uint8_t hue, float audio_level, uint32_t t_ms) {
    if (audio_level < 0) audio_level = 0;
    if (audio_level > 1) audio_level = 1;
    DisplayClear(Rgb(12, 10, 8));
    uint16_t body = Rgb(static_cast<uint8_t>(40 + hue), static_cast<uint8_t>(80 + hue / 2),
                        static_cast<uint8_t>(70 + (180 - hue) / 2));
    DisplayFillRect(28, 24, 72, 64, body);
    int blink = ((t_ms / 200) % 20 == 0) ? 1 : 4;
    DisplayFillRect(46, 48, 8, blink, Rgb(20, 16, 12));
    DisplayFillRect(74, 48, 8, blink, Rgb(20, 16, 12));
    int mouth = 4 + static_cast<int>(audio_level * 10);
    DisplayFillRect(52, 74, 24, mouth, Rgb(30, 18, 14));
    if (name) {
        int w = DisplayTextWidth(name, 1);
        DisplayText((128 - w) / 2, 108, name, Rgb(230, 190, 90), 1);
    }
}

void FaceDrawHandoff(uint32_t t_ms) {
    if (!EnsureFaceBuffers()) {
        return;
    }
    PrepareSprites();
    memcpy(g_frame, kFaceNeutral, kFrameBytes);
    DrawEye(FaceMood::kThinking, 0.f, t_ms);
    int sweep = static_cast<int>((t_ms / 12) % 148) - 10;
    uint32_t seed = t_ms * 1664525u + 1013904223u;
    for (int y = 0; y < kH; ++y) {
        int dist = y - sweep;
        if (dist < 0) dist = -dist;
        if (dist > 7) {
            continue;
        }
        for (int x = 0; x < kW; ++x) {
            seed = seed * 1664525u + 1013904223u;
            uint8_t v = static_cast<uint8_t>(40 + (seed >> 16) % 180);
            if (dist < 3 || (seed & 1)) {
                Plot(x, y, Rgb(v, v, v));
            }
        }
    }
    Present(0, 0);
    DisplayText(40, 118, "TUNING", Rgb(240, 180, 70), 1);
}
