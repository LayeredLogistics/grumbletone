#include "settings_store.h"

#include <nvs.h>
#include <nvs_flash.h>

namespace {

std::string GetStr(nvs_handle_t nvs, const char* key, const std::string& fallback) {
    size_t len = 0;
    if (nvs_get_str(nvs, key, nullptr, &len) != ESP_OK || len == 0) {
        return fallback;
    }
    std::string out(len, '\0');
    if (nvs_get_str(nvs, key, out.data(), &len) != ESP_OK) {
        return fallback;
    }
    if (!out.empty() && out.back() == '\0') {
        out.pop_back();
    }
    return out;
}

}  // namespace

DeviceSettings LoadSettings() {
    DeviceSettings s;
    nvs_handle_t nvs;
    if (nvs_open("grumble", NVS_READONLY, &nvs) != ESP_OK) {
        return s;
    }
    s.wifi_ssid = GetStr(nvs, "ssid", "");
    s.wifi_pass = GetStr(nvs, "pass", "");
    s.api_key = GetStr(nvs, "api_key", "");
    s.model = GetStr(nvs, "model", "gemini-live-1");
    s.drive_client_id = GetStr(nvs, "drv_id", "");
    s.drive_client_secret = GetStr(nvs, "drv_secret", "");
    s.ota_url = GetStr(nvs, "ota_url", "");
    int32_t quiet_start = 22;
    int32_t quiet_end = 7;
    if (nvs_get_i32(nvs, "quiet_start", &quiet_start) == ESP_OK) {
        s.quiet_start = quiet_start;
    }
    if (nvs_get_i32(nvs, "quiet_end", &quiet_end) == ESP_OK) {
        s.quiet_end = quiet_end;
    }
    int32_t gap_x = 0;
    int32_t gap_y = 0;
    if (nvs_get_i32(nvs, "gap_x", &gap_x) == ESP_OK) {
        s.gap_x = gap_x;
    }
    if (nvs_get_i32(nvs, "gap_y", &gap_y) == ESP_OK) {
        s.gap_y = gap_y;
    }
    int32_t v = 70;
    if (nvs_get_i32(nvs, "volume", &v) == ESP_OK) {
        s.volume = v;
    }
    uint8_t flag = 1;
    if (nvs_get_u8(nvs, "subs", &flag) == ESP_OK) {
        s.subtitles = flag != 0;
    }
    flag = 0;
    if (nvs_get_u8(nvs, "bench", &flag) == ESP_OK) {
        s.bench_mode = flag != 0;
    }
    nvs_close(nvs);
    if (s.model.empty()) {
        s.model = "gemini-live-1";
    }
    if (s.volume < 10) {
        s.volume = 10;
    }
    if (s.volume > 100) {
        s.volume = 100;
    }
    if (s.quiet_start < 0 || s.quiet_start > 23) {
        s.quiet_start = 22;
    }
    if (s.quiet_end < 0 || s.quiet_end > 23) {
        s.quiet_end = 7;
    }
    return s;
}

bool SaveSettings(const DeviceSettings& s) {
    nvs_handle_t nvs;
    if (nvs_open("grumble", NVS_READWRITE, &nvs) != ESP_OK) {
        return false;
    }
    bool ok = nvs_set_str(nvs, "ssid", s.wifi_ssid.c_str()) == ESP_OK &&
              nvs_set_str(nvs, "pass", s.wifi_pass.c_str()) == ESP_OK &&
              nvs_set_str(nvs, "api_key", s.api_key.c_str()) == ESP_OK &&
              nvs_set_str(nvs, "model", s.model.c_str()) == ESP_OK &&
              nvs_set_str(nvs, "drv_id", s.drive_client_id.c_str()) == ESP_OK &&
              nvs_set_str(nvs, "drv_secret", s.drive_client_secret.c_str()) == ESP_OK &&
              nvs_set_str(nvs, "ota_url", s.ota_url.c_str()) == ESP_OK &&
              nvs_set_i32(nvs, "volume", s.volume) == ESP_OK &&
              nvs_set_u8(nvs, "subs", s.subtitles ? 1 : 0) == ESP_OK &&
              nvs_set_u8(nvs, "bench", s.bench_mode ? 1 : 0) == ESP_OK &&
              nvs_set_i32(nvs, "quiet_start", s.quiet_start) == ESP_OK &&
              nvs_set_i32(nvs, "quiet_end", s.quiet_end) == ESP_OK &&
              nvs_set_i32(nvs, "gap_x", s.gap_x) == ESP_OK &&
              nvs_set_i32(nvs, "gap_y", s.gap_y) == ESP_OK &&
              nvs_commit(nvs) == ESP_OK;
    nvs_close(nvs);
    return ok;
}

bool SettingsReady(const DeviceSettings& s) {
    return !s.wifi_ssid.empty() && !s.api_key.empty();
}

std::string MaskSecret(const std::string& value) {
    if (value.empty()) {
        return "not set";
    }
    std::string out;
    if (value.size() <= 8) {
        out.assign(value.size(), '*');
    } else {
        out = value.substr(0, 4) + "..." + value.substr(value.size() - 4);
    }
    out += ", " + std::to_string(value.size()) + " chars";
    return out;
}
