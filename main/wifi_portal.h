#pragma once

#include "settings_store.h"

#include <string>

// Connects with stored credentials. Returns true when the station has an IP.
bool WifiConnect(const DeviceSettings& settings, int timeout_ms);

// Starts the setup access point and captive page. Blocks until the user saves
// Wi-Fi and an API key, then reboots.
void WifiStartSetupPortal(const DeviceSettings& current);

std::string WifiApName();
bool WifiIsConnected();
// Plain-language last disconnect or join result. Empty when online.
std::string WifiStatusText();
// Prints mode, AP, DHCP, httpd, STA, and heap every 5 s.
void WifiStartStatusLog();
// One models-list call. Returns OK or a short error. Does not log the key.
std::string WifiTestGeminiKey(const std::string& api_key);
