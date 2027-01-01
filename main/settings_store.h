#pragma once

#include <string>

struct DeviceSettings {
    std::string wifi_ssid;
    std::string wifi_pass;
    std::string api_key;
    std::string model = "gemini-live-1";
    int volume = 70;
    bool subtitles = true;
    bool bench_mode = false;
    bool pocket_lock = false;
    std::string drive_client_id;
    std::string drive_client_secret;
    int quiet_start = 22;
    int quiet_end = 7;
    std::string ota_url;
    int gap_x = 0;
    int gap_y = 0;
};

DeviceSettings LoadSettings();
bool SaveSettings(const DeviceSettings& settings);
bool SettingsReady(const DeviceSettings& settings);
// First 4 and last 4 characters plus length. Short values stay fully masked.
std::string MaskSecret(const std::string& value);
