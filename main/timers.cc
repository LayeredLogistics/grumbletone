#include "timers.h"

#include <cJSON.h>
#include <esp_timer.h>

#include <cstdio>
#include <mutex>

namespace {

constexpr int kMaxTimers = 8;
constexpr const char* kPath = "/store/timers.json";

struct Slot {
    std::string label;
    int64_t due_us = 0;
};

std::mutex g_mu;
Slot g_slots[kMaxTimers];
int g_count = 0;
bool g_alarm = false;
std::string g_alarm_label;
bool g_chime = false;
bool g_announce = false;

void SaveLocked() {
    cJSON* root = cJSON_CreateArray();
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < g_count; ++i) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "label", g_slots[i].label.c_str());
        int remain = static_cast<int>((g_slots[i].due_us - now) / 1000000);
        if (remain < 0) {
            remain = 0;
        }
        cJSON_AddNumberToObject(item, "remain", remain);
        cJSON_AddItemToArray(root, item);
    }
    char* printed = cJSON_PrintUnformatted(root);
    if (printed) {
        FILE* f = fopen(kPath, "wb");
        if (f) {
            fputs(printed, f);
            fclose(f);
        }
        cJSON_free(printed);
    }
    cJSON_Delete(root);
}

}  // namespace

void TimersInit() {
    FILE* f = fopen(kPath, "rb");
    if (!f) {
        return;
    }
    std::string raw;
    char buf[128];
    while (fgets(buf, sizeof(buf), f)) {
        raw += buf;
    }
    fclose(f);
    cJSON* root = cJSON_Parse(raw.c_str());
    if (!cJSON_IsArray(root)) {
        if (root) {
            cJSON_Delete(root);
        }
        return;
    }
    std::lock_guard<std::mutex> lock(g_mu);
    g_count = 0;
    int64_t now = esp_timer_get_time();
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, root) {
        if (g_count >= kMaxTimers) {
            break;
        }
        const cJSON* label = cJSON_GetObjectItem(item, "label");
        const cJSON* remain = cJSON_GetObjectItem(item, "remain");
        if (!cJSON_IsString(label) || !cJSON_IsNumber(remain) || remain->valueint <= 0) {
            continue;
        }
        g_slots[g_count].label = label->valuestring;
        g_slots[g_count].due_us = now + static_cast<int64_t>(remain->valueint) * 1000000;
        g_count++;
    }
    cJSON_Delete(root);
}

void TimersPoll() {
    std::lock_guard<std::mutex> lock(g_mu);
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < g_count;) {
        if (now >= g_slots[i].due_us) {
            g_alarm = true;
            g_alarm_label = g_slots[i].label;
            g_chime = true;
            g_announce = true;
            for (int j = i; j < g_count - 1; ++j) {
                g_slots[j] = g_slots[j + 1];
            }
            g_count--;
            SaveLocked();
        } else {
            ++i;
        }
    }
}

std::string TimersSet(const std::string& label, int seconds) {
    if (seconds < 1) {
        seconds = 1;
    }
    if (seconds > 24 * 3600) {
        seconds = 24 * 3600;
    }
    std::string name = label.empty() ? "TIMER" : label;
    if (name.size() > 16) {
        name.resize(16);
    }
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_count >= kMaxTimers) {
        return "{\"error\":\"timer list full\"}";
    }
    g_slots[g_count].label = name;
    g_slots[g_count].due_us = esp_timer_get_time() + static_cast<int64_t>(seconds) * 1000000;
    g_count++;
    SaveLocked();
    return "{\"ok\":true}";
}

std::vector<BenchTimer> TimersList() {
    std::lock_guard<std::mutex> lock(g_mu);
    std::vector<BenchTimer> out;
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < g_count; ++i) {
        BenchTimer t;
        t.label = g_slots[i].label;
        t.remaining_s = static_cast<int>((g_slots[i].due_us - now) / 1000000);
        if (t.remaining_s < 0) {
            t.remaining_s = 0;
        }
        out.push_back(t);
    }
    return out;
}

std::string TimersListText() {
    auto list = TimersList();
    if (list.empty()) {
        return "NONE";
    }
    std::string out;
    for (const auto& t : list) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%s %ds\n", t.label.c_str(), t.remaining_s);
        out += buf;
    }
    return out;
}

bool TimersAlarmActive() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_alarm;
}

std::string TimersAlarmLabel() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_alarm_label;
}

void TimersDismissAlarm() {
    std::lock_guard<std::mutex> lock(g_mu);
    g_alarm = false;
}

bool TimersTakeChime() {
    std::lock_guard<std::mutex> lock(g_mu);
    bool v = g_chime;
    g_chime = false;
    return v;
}

bool TimersTakeAnnounce(std::string& label) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_announce) {
        return false;
    }
    g_announce = false;
    label = g_alarm_label;
    return true;
}
