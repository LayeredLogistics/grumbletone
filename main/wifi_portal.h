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
// Starts SNTP once and waits until the clock is in 2026 or later, or timeout.
bool WifiEnsureClock(int timeout_ms);
void WifiNoteGeminiStatus(const std::string& text);
void WifiNoteLatency(const std::string& text);
// Keep the station radio out of power save while a Live session is active.
void WifiHoldRadioAwake();
// Checks the key, the saved model, and the Live socket. Does not log the key.
std::string WifiTestGeminiKey(const std::string& api_key);
