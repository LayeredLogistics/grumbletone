#include "idle.h"

#include <esp_random.h>
#include <esp_timer.h>

namespace {

int64_t g_idle_since_us = 0;
int64_t g_next_us = 0;
int64_t g_until_us = 0;
const char* g_banner = "";
int g_sound = 0;
bool g_sound_sent = false;

}  // namespace

const char* IdlePoll(bool radio_idle, bool silent, int* sound) {
    if (sound) {
        *sound = 0;
    }
    int64_t now = esp_timer_get_time();
    if (!radio_idle) {
        g_idle_since_us = 0;
        g_until_us = 0;
        g_banner = "";
        return "";
    }
    if (g_idle_since_us == 0) {
        g_idle_since_us = now;
        g_next_us = now + (90 + static_cast<int>(esp_random() % 90)) * 1000000LL;
    }
    if (now < g_until_us) {
        if (sound && !silent && !g_sound_sent) {
            *sound = g_sound;
            g_sound_sent = true;
        }
        return g_banner;
    }
    g_banner = "";
    if (now < g_next_us || now - g_idle_since_us < 45LL * 1000000) {
        return "";
    }
    int pick = static_cast<int>(esp_random() % 4);
    if (pick == 0) {
        g_banner = "DOZING";
        g_sound = 1;
    } else if (pick == 1) {
        g_banner = "TUNING";
        g_sound = 2;
    } else if (pick == 2) {
        g_banner = "KNOBS";
        g_sound = 0;
    } else {
        g_banner = "GRUMBLE";
        g_sound = 3;
    }
    g_until_us = now + 4LL * 1000000;
    g_next_us = now + (120 + static_cast<int>(esp_random() % 120)) * 1000000LL;
    g_sound_sent = false;
    if (sound && !silent) {
        *sound = g_sound;
        g_sound_sent = true;
    }
    return g_banner;
}
