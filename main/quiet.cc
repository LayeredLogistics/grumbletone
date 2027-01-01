#include "quiet.h"

#include <ctime>

namespace {

int g_start = 22;
int g_end = 7;
bool g_synced = false;

}  // namespace

void QuietNoteClockSynced() { g_synced = true; }

bool QuietClockSynced() { return g_synced; }

void QuietSetWindow(int start_hour, int end_hour) {
    g_start = start_hour;
    g_end = end_hour;
}

bool QuietActive() {
    if (!QuietClockSynced()) {
        return false;
    }
    time_t now = time(nullptr);
    if (now < 1700000000) {
        return false;
    }
    struct tm local {};
    localtime_r(&now, &local);
    int hour = local.tm_hour;
    if (g_start == g_end) {
        return false;
    }
    if (g_start < g_end) {
        return hour >= g_start && hour < g_end;
    }
    return hour >= g_start || hour < g_end;
}

int QuietVolume(int volume) {
    if (!QuietActive()) {
        return volume;
    }
    int quiet = volume * 40 / 100;
    if (quiet < 10) {
        quiet = 10;
    }
    return quiet;
}
