#include "display.h"
#include "face.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static void WritePpm(const char* path) {
    FILE* out = fopen(path, "wb");
    if (!out) {
        return;
    }
    fprintf(out, "P6\n128 128\n255\n");
    const uint16_t* fb = DisplayFramebuffer();
    for (int i = 0; i < 128 * 128; ++i) {
        uint16_t c = fb[i];
        uint8_t rgb[3] = {
            static_cast<uint8_t>(((c >> 11) & 31) * 255 / 31),
            static_cast<uint8_t>(((c >> 5) & 63) * 255 / 63),
            static_cast<uint8_t>((c & 31) * 255 / 31),
        };
        fwrite(rgb, 1, 3, out);
    }
    fclose(out);
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: host_face MODE OUTDIR FRAMES\n");
        return 2;
    }
    const char* mode = argv[1];
    const char* outdir = argv[2];
    int frames = atoi(argv[3]);
    FaceMood mood = FaceMoodFromName(mode);
    bool handoff = strcmp(mode, "handoff") == 0;
    bool knob = strcmp(mode, "knob") == 0;
    bool pop = strcmp(mode, "tube_pop") == 0;
    if (knob) {
        mood = FaceMood::kIdle;
        FaceKickKnobGag();
    }
    if (pop) {
        mood = FaceMood::kError;
    }

    for (int i = 0; i < frames; ++i) {
        uint32_t t = static_cast<uint32_t>(i * 80);
        float level = 0.f;
        if (mood == FaceMood::kTalking) {
            level = 0.25f + 0.7f * ((i % 6) / 5.f);
        }
        if (handoff) {
            FaceDrawHandoff(t);
        } else {
            FaceDraw(mood, level, t, 87);
        }
        char path[256];
        snprintf(path, sizeof(path), "%s/frame_%03d.ppm", outdir, i);
        WritePpm(path);
    }
    return 0;
}
