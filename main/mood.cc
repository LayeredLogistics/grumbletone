#include "mood.h"

#include <nvs.h>

#include <ctime>

namespace {

int g_score = 0;  // negative is cranky, positive is cheerful
int g_battery = 100;

void Save() {
    nvs_handle_t nvs;
    if (nvs_open("grumble", NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    nvs_set_i32(nvs, "mood", g_score);
    nvs_commit(nvs);
    nvs_close(nvs);
}

void Clamp() {
    if (g_score > 3) {
        g_score = 3;
    }
    if (g_score < -3) {
        g_score = -3;
    }
}

int HourBias() {
    time_t now = time(nullptr);
    if (now < 1700000000) {
        return 0;
    }
    struct tm local {};
    localtime_r(&now, &local);
    if (local.tm_hour < 9) {
        return -1;
    }
    return 0;
}

int Effective() {
    int score = g_score + HourBias();
    if (g_battery >= 0 && g_battery < 20) {
        score -= 1;
    }
    return score;
}

}  // namespace

void MoodInit() {
    nvs_handle_t nvs;
    if (nvs_open("grumble", NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    int32_t score = 0;
    if (nvs_get_i32(nvs, "mood", &score) == ESP_OK) {
        g_score = score;
    }
    nvs_close(nvs);
    Clamp();
}

void MoodCheer() {
    g_score += 1;
    Clamp();
    Save();
}

void MoodCrank() {
    g_score -= 1;
    Clamp();
    Save();
}

void MoodNoteBattery(int percent) { g_battery = percent; }

FaceMood MoodFace() {
    int score = Effective();
    if (score <= -2) {
        return FaceMood::kAnnoyed;
    }
    if (score >= 2) {
        return FaceMood::kHappy;
    }
    return FaceMood::kIdle;
}

std::string MoodPrompt() {
    int score = Effective();
    if (score <= -2) {
        return " Mood: you are especially cranky just now. Keep the grumble, then help.";
    }
    if (score >= 2) {
        return " Mood: a recent win has you almost cheerful. Stay brief.";
    }
    if (score < 0) {
        return " Mood: you are a bit short this morning or after a snag.";
    }
    return " Mood: ordinary bench grumble.";
}
