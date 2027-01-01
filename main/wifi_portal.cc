#include "wifi_portal.h"

#include "display.h"

#include <esp_event.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <lwip/sockets.h>

#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define TAG "wifi"

namespace {

constexpr EventBits_t kGotIpBit = BIT0;
constexpr int kMaxSsid = 32;
constexpr int kMaxPass = 63;

EventGroupHandle_t wifi_events = nullptr;
esp_netif_t* sta_netif = nullptr;
esp_netif_t* ap_netif = nullptr;
bool wifi_ready = false;
bool handlers_ready = false;
bool sta_started = false;
bool connected = false;
bool sta_reconnect = false;
int reconnect_backoff_ms = 1000;
esp_timer_handle_t reconnect_timer = nullptr;
std::string ap_name;
std::string status_text = "not connected";
int last_reason = 0;
DeviceSettings pending;
bool portal_saved = false;
httpd_handle_t http_server = nullptr;
bool dns_started = false;

struct ScanHit {
    std::string ssid;
    int rssi = -127;
    int channel = 0;
};
std::vector<ScanHit> scan_hits;

const char* ReasonText(int reason) {
    switch (reason) {
        case 0:
            return "not connected";
        case WIFI_REASON_NO_AP_FOUND:
        case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
            return "network not found";
        case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
            return "no compatible security";
        case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_AUTH_EXPIRE:
        case WIFI_REASON_802_1X_AUTH_FAILED:
        case WIFI_REASON_MIC_FAILURE:
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_IE_IN_4WAY_DIFFERS:
            return "wrong password or auth fail";
        case WIFI_REASON_ASSOC_FAIL:
        case WIFI_REASON_ASSOC_NOT_AUTHED:
            return "association failed";
        case WIFI_REASON_BEACON_TIMEOUT:
            return "lost the access point";
        case WIFI_REASON_CONNECTION_FAIL:
            return "connection failed";
        case WIFI_REASON_DISASSOC_DUE_TO_INACTIVITY:
            return "access point timed out";
        case WIFI_REASON_ASSOC_TOOMANY:
            return "access point is full";
        default:
            return "connection failed";
    }
}

void SetStatus(const char* text) {
    status_text = text ? text : "";
    ESP_LOGI(TAG, "status: %s", status_text.c_str());
}

void ApplyRadioTweaks() {
    wifi_country_t country = {};
    memcpy(country.cc, "US", 3);
    country.schan = 1;
    country.nchan = 11;
    country.max_tx_power = 80;
    country.policy = WIFI_COUNTRY_POLICY_MANUAL;
    esp_err_t cerr = esp_wifi_set_country(&country);
    ESP_LOGI(TAG, "country US channels 1-11: %s", esp_err_to_name(cerr));
    esp_wifi_set_country_code("US", false);

    esp_err_t ps = esp_wifi_set_ps(WIFI_PS_NONE);
    ESP_LOGI(TAG, "power save off: %s", esp_err_to_name(ps));
}

void ApplyTxPower() {
    esp_err_t err = esp_wifi_set_max_tx_power(80);
    int8_t got = 0;
    esp_wifi_get_max_tx_power(&got);
    ESP_LOGI(TAG, "tx power set %s, now %d (0.25 dBm units)", esp_err_to_name(err), got);
}

void FillStaConfig(wifi_config_t* sta, const DeviceSettings& settings) {
    memset(sta, 0, sizeof(*sta));
    size_t ssid_len = settings.wifi_ssid.size();
    if (ssid_len > kMaxSsid) {
        ssid_len = kMaxSsid;
    }
    memcpy(sta->sta.ssid, settings.wifi_ssid.data(), ssid_len);
    size_t pass_len = settings.wifi_pass.size();
    if (pass_len > kMaxPass) {
        pass_len = kMaxPass;
    }
    memcpy(sta->sta.password, settings.wifi_pass.data(), pass_len);
    sta->sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    sta->sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    sta->sta.threshold.rssi = -127;
    // WPA/WPA2 or weaker. Do not require WPA3. A mixed WPA/WPA2 threshold is
    // treated as WPA2 by the driver, so the floor is WPA.
    sta->sta.threshold.authmode = WIFI_AUTH_WPA_PSK;
    if (settings.wifi_pass.empty()) {
        sta->sta.threshold.authmode = WIFI_AUTH_OPEN;
    }
    sta->sta.pmf_cfg.capable = true;
    sta->sta.pmf_cfg.required = false;
    sta->sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    sta->sta.failure_retry_cnt = 3;
    ESP_LOGI(TAG, "sta config ssid='%s' ssid_len=%u pass_len=%u auth_floor=%d scan=all pmf=capable",
             settings.wifi_ssid.c_str(), static_cast<unsigned>(ssid_len),
             static_cast<unsigned>(pass_len), static_cast<int>(sta->sta.threshold.authmode));
}

void ReconnectLater(void*) {
    if (!sta_reconnect) {
        return;
    }
    ESP_LOGI(TAG, "reconnect attempt");
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_connect: %s", esp_err_to_name(err));
    }
}

void ScheduleReconnect() {
    if (!sta_reconnect || reconnect_timer == nullptr) {
        return;
    }
    esp_timer_stop(reconnect_timer);
    ESP_LOGI(TAG, "retry in %d ms", reconnect_backoff_ms);
    esp_timer_start_once(reconnect_timer, static_cast<uint64_t>(reconnect_backoff_ms) * 1000);
    if (reconnect_backoff_ms < 8000) {
        reconnect_backoff_ms *= 2;
    }
}

void OnWifi(void*, esp_event_base_t base, int32_t id, void* data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        sta_started = true;
        ESP_LOGI(TAG, "STA_START");
        ApplyTxPower();
        if (sta_reconnect) {
            esp_err_t err = esp_wifi_connect();
            ESP_LOGI(TAG, "connect after STA_START: %s", esp_err_to_name(err));
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        connected = false;
        auto* event = static_cast<wifi_event_sta_disconnected_t*>(data);
        last_reason = event ? event->reason : 0;
        SetStatus(ReasonText(last_reason));
        ESP_LOGW(TAG, "STA_DISCONNECTED reason=%d (%s) ssid_len=%u", last_reason,
                 ReasonText(last_reason), event ? event->ssid_len : 0);
        if (wifi_events) {
            xEventGroupClearBits(wifi_events, kGotIpBit);
        }
        ScheduleReconnect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "STA_CONNECTED, waiting for DHCP");
        SetStatus("waiting for address");
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        connected = true;
        last_reason = 0;
        reconnect_backoff_ms = 1000;
        SetStatus("online");
        if (wifi_events) {
            xEventGroupSetBits(wifi_events, kGotIpBit);
        }
        auto* event = static_cast<ip_event_got_ip_t*>(data);
        ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&event->ip_info.ip));
        ApplyTxPower();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        connected = false;
        SetStatus("lost address");
        ESP_LOGW(TAG, "lost IP");
    }
}

bool EnsureWifi() {
    if (wifi_ready) {
        return true;
    }
    esp_err_t netif = esp_netif_init();
    if (netif != ESP_OK && netif != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "netif init failed: %s", esp_err_to_name(netif));
        return false;
    }
    esp_err_t loop = esp_event_loop_create_default();
    if (loop != ESP_OK && loop != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event loop failed: %s", esp_err_to_name(loop));
        return false;
    }
    if (wifi_events == nullptr) {
        wifi_events = xEventGroupCreate();
    }
    if (reconnect_timer == nullptr) {
        const esp_timer_create_args_t timer_args = {
            .callback = &ReconnectLater,
            .arg = nullptr,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "wifi_re",
            .skip_unhandled_events = true,
        };
        esp_timer_create(&timer_args, &reconnect_timer);
    }
    if (sta_netif == nullptr) {
        sta_netif = esp_netif_create_default_wifi_sta();
    }
    if (ap_netif == nullptr) {
        ap_netif = esp_netif_create_default_wifi_ap();
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t init_err = esp_wifi_init(&cfg);
    if (init_err != ESP_OK && init_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "wifi init failed: %s", esp_err_to_name(init_err));
        return false;
    }
    if (!handlers_ready) {
        if (esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &OnWifi, nullptr) != ESP_OK ||
            esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &OnWifi, nullptr) != ESP_OK ||
            esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, &OnWifi, nullptr) != ESP_OK) {
            ESP_LOGE(TAG, "wifi handler register failed");
            return false;
        }
        handlers_ready = true;
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    ApplyRadioTweaks();
    wifi_ready = true;
    ESP_LOGI(TAG, "wifi stack ready");
    return wifi_events != nullptr;
}

std::string Trim(const std::string& in) {
    size_t a = 0;
    size_t b = in.size();
    while (a < b && (in[a] == ' ' || in[a] == '\t' || in[a] == '\r' || in[a] == '\n')) {
        ++a;
    }
    while (b > a && (in[b - 1] == ' ' || in[b - 1] == '\t' || in[b - 1] == '\r' || in[b - 1] == '\n')) {
        --b;
    }
    return in.substr(a, b - a);
}

int HexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string UrlDecode(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '+') {
            out.push_back(' ');
        } else if (in[i] == '%' && i + 2 < in.size()) {
            int hi = HexVal(in[i + 1]);
            int lo = HexVal(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
            } else {
                out.push_back(in[i]);
            }
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

std::string FormValue(const std::string& body, const char* key) {
    std::string needle = std::string(key) + "=";
    size_t pos = 0;
    while (pos < body.size()) {
        size_t amp = body.find('&', pos);
        std::string pair = body.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        if (pair.rfind(needle, 0) == 0) {
            return UrlDecode(pair.substr(needle.size()));
        }
        if (amp == std::string::npos) {
            break;
        }
        pos = amp + 1;
    }
    return {};
}

std::string HtmlEscape(const std::string& in) {
    std::string out;
    for (char c : in) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else out.push_back(c);
    }
    return out;
}

std::string QueryValue(httpd_req_t* req, const char* key) {
    size_t len = httpd_req_get_url_query_len(req) + 1;
    if (len <= 1) {
        return {};
    }
    std::string query(len, '\0');
    if (httpd_req_get_url_query_str(req, query.data(), len) != ESP_OK) {
        return {};
    }
    char value[96] = {};
    if (httpd_query_key_value(query.c_str(), key, value, sizeof(value)) != ESP_OK) {
        return {};
    }
    return UrlDecode(value);
}

void RunScan() {
    scan_hits.clear();
    wifi_scan_config_t scan = {};
    scan.show_hidden = false;
    scan.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    ESP_LOGI(TAG, "scan start");
    esp_err_t err = esp_wifi_scan_start(&scan, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan failed: %s", esp_err_to_name(err));
        return;
    }
    uint16_t count = 0;
    esp_wifi_scan_get_ap_num(&count);
    if (count > 24) {
        count = 24;
    }
    std::vector<wifi_ap_record_t> records(count);
    if (count == 0 || esp_wifi_scan_get_ap_records(&count, records.data()) != ESP_OK) {
        ESP_LOGI(TAG, "scan found 0");
        return;
    }
    for (uint16_t i = 0; i < count; ++i) {
        if (records[i].primary < 1 || records[i].primary > 11) {
            continue;
        }
        std::string ssid(reinterpret_cast<char*>(records[i].ssid));
        if (ssid.empty()) {
            continue;
        }
        bool replaced = false;
        for (auto& hit : scan_hits) {
            if (hit.ssid == ssid) {
                if (records[i].rssi > hit.rssi) {
                    hit.rssi = records[i].rssi;
                    hit.channel = records[i].primary;
                }
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            scan_hits.push_back({ssid, records[i].rssi, records[i].primary});
        }
        ESP_LOGI(TAG, "scan ssid='%s' rssi=%d ch=%d auth=%d", ssid.c_str(), records[i].rssi,
                 records[i].primary, records[i].authmode);
    }
    std::sort(scan_hits.begin(), scan_hits.end(),
              [](const ScanHit& a, const ScanHit& b) { return a.rssi > b.rssi; });
    ESP_LOGI(TAG, "scan kept %u networks", static_cast<unsigned>(scan_hits.size()));
}

esp_err_t RootGet(httpd_req_t* req) {
    std::string pick = Trim(QueryValue(req, "pick"));
    if (!pick.empty() && pick.size() <= kMaxSsid) {
        pending.wifi_ssid = pick;
    }
    if (QueryValue(req, "scan") == "1" || scan_hits.empty()) {
        RunScan();
    }

    std::string page =
        "<!doctype html><html><head><meta name=viewport content='width=device-width'>"
        "<title>Grumbletone setup</title>"
        "<style>body{font-family:sans-serif;background:#1a120c;color:#f0d2a0;margin:24px}"
        "input,button,select{font-size:16px;width:100%;margin:6px 0;padding:8px;box-sizing:border-box}"
        "button{background:#c45a12;color:#fff;border:0}"
        "a{color:#9ddea0} .status{padding:8px;background:#2a1c12;margin:8px 0}</style></head><body>"
        "<h1>Grumbletone</h1>"
        "<div class=status>Status: " +
        HtmlEscape(status_text) +
        "</div>"
        "<p>Pick a 2.4 GHz network, or type the name. Then enter the Wi-Fi password and a Gemini API key. "
        "The key stays in this device's flash.</p>"
        "<p><a href='/?scan=1'>Scan again</a></p><ul>";
    for (const auto& hit : scan_hits) {
        char rssi[16];
        snprintf(rssi, sizeof(rssi), "%d", hit.rssi);
        page += "<li><a href='/?pick=";
        // Query values are decoded on the way back in. Escape for HTML, and
        // percent-encode spaces so the link stays intact.
        std::string enc;
        for (unsigned char c : hit.ssid) {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '-' || c == '_' || c == '.') {
                enc.push_back(static_cast<char>(c));
            } else {
                char buf[8];
                snprintf(buf, sizeof(buf), "%%%02X", c);
                enc += buf;
            }
        }
        page += enc + "'>" + HtmlEscape(hit.ssid) + "</a> " + rssi + " dBm, ch " +
                std::to_string(hit.channel) + "</li>";
    }
    if (scan_hits.empty()) {
        page += "<li>No 2.4 GHz networks found. Type the name below.</li>";
    }
    page +=
        "</ul><form method=POST action=/save>"
        "<label>Wi-Fi name</label><input name=ssid maxlength=32 value=\"" +
        HtmlEscape(pending.wifi_ssid) +
        "\">"
        "<label>Wi-Fi password</label><input name=pass type=password maxlength=63>"
        "<label>Gemini API key</label><input name=key type=password autocomplete=off>"
        "<label>Live model id</label><input name=model value=\"" +
        HtmlEscape(pending.model.empty() ? "gemini-live-1" : pending.model) +
        "\">"
        "<label>Drive OAuth client id</label><input name=drvid value=\"" +
        HtmlEscape(pending.drive_client_id) +
        "\">"
        "<label>Drive OAuth client secret</label><input name=drvsecret type=password autocomplete=off>"
        "<label>Quiet hours start (0-23, America/New_York)</label><input name=qstart value=\"" +
        std::to_string(pending.quiet_start) +
        "\">"
        "<label>Quiet hours end (0-23)</label><input name=qend value=\"" +
        std::to_string(pending.quiet_end) +
        "\">"
        "<label>Firmware update URL (https)</label><input name=ota value=\"" +
        HtmlEscape(pending.ota_url) + "\">"
        "<button type=submit>Save and reboot</button></form>"
        "<p>Leave the key or the Drive secret blank to keep the value already stored. "
        "The Drive client must be a TVs and Limited Input devices client, with only the drive.file scope.</p>"
        "</body></html>";
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, page.c_str(), page.size());
}

esp_err_t SavePost(httpd_req_t* req) {
    if (req->content_len <= 0 || req->content_len > 8192) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad form");
        return ESP_FAIL;
    }
    std::string body(req->content_len, '\0');
    int got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body.data() + got, body.size() - got);
        if (n <= 0) {
            return ESP_FAIL;
        }
        got += n;
    }
    std::string ssid = Trim(FormValue(body, "ssid"));
    std::string pass = FormValue(body, "pass");
    while (!pass.empty() && (pass.back() == '\r' || pass.back() == '\n')) {
        pass.pop_back();
    }
    std::string key = Trim(FormValue(body, "key"));
    std::string model = Trim(FormValue(body, "model"));
    std::string drive_id = Trim(FormValue(body, "drvid"));
    std::string drive_secret = FormValue(body, "drvsecret");
    std::string quiet_start = FormValue(body, "qstart");
    std::string quiet_end = FormValue(body, "qend");
    std::string ota_url = Trim(FormValue(body, "ota"));
    ESP_LOGI(TAG, "portal save ssid='%s' ssid_len=%u pass_len=%u key_len=%u", ssid.c_str(),
             static_cast<unsigned>(ssid.size()), static_cast<unsigned>(pass.size()),
             static_cast<unsigned>(key.size()));
    if (ssid.empty() || ssid.size() > kMaxSsid) {
        httpd_resp_sendstr(req, "Wi-Fi name is required, up to 32 characters.");
        return ESP_OK;
    }
    if (pass.size() > kMaxPass) {
        httpd_resp_sendstr(req, "Wi-Fi password is too long.");
        return ESP_OK;
    }
    pending.wifi_ssid = ssid;
    if (!pass.empty()) {
        pending.wifi_pass = pass;
    }
    if (!key.empty()) {
        pending.api_key = key;
    }
    if (!model.empty()) {
        pending.model = model;
    }
    if (!drive_id.empty()) {
        pending.drive_client_id = drive_id;
    }
    if (!drive_secret.empty()) {
        pending.drive_client_secret = drive_secret;
    }
    if (!quiet_start.empty()) {
        pending.quiet_start = atoi(quiet_start.c_str());
    }
    if (!quiet_end.empty()) {
        pending.quiet_end = atoi(quiet_end.c_str());
    }
    if (!ota_url.empty()) {
        pending.ota_url = ota_url;
    }
    if (pending.api_key.empty()) {
        httpd_resp_sendstr(req, "A Gemini API key is required.");
        return ESP_OK;
    }
    if (!SaveSettings(pending)) {
        httpd_resp_sendstr(req, "Could not save settings. Try again.");
        return ESP_OK;
    }
    DeviceSettings check = LoadSettings();
    if (check.wifi_ssid != pending.wifi_ssid || check.wifi_pass != pending.wifi_pass) {
        ESP_LOGE(TAG, "NVS readback mismatch ssid_len=%u pass_len=%u",
                 static_cast<unsigned>(check.wifi_ssid.size()),
                 static_cast<unsigned>(check.wifi_pass.size()));
        httpd_resp_sendstr(req, "Saved settings did not read back. Try again.");
        return ESP_OK;
    }
    ESP_LOGI(TAG, "NVS saved ssid='%s' pass_len=%u", check.wifi_ssid.c_str(),
             static_cast<unsigned>(check.wifi_pass.size()));
    portal_saved = true;
    httpd_resp_sendstr(req, "Saved. Grumbletone is rebooting.");
    return ESP_OK;
}

esp_err_t RedirectGet(httpd_req_t* req) {
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, nullptr, 0);
}

void DnsTask(void*) {
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        vTaskDelete(nullptr);
        return;
    }
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(sock);
        vTaskDelete(nullptr);
        return;
    }
    uint8_t buf[512];
    while (true) {
        sockaddr_in from = {};
        socklen_t fromlen = sizeof(from);
        int n = recvfrom(sock, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromlen);
        if (n < 12) {
            continue;
        }
        buf[2] = 0x81;
        buf[3] = 0x80;
        buf[6] = 0;
        buf[7] = 1;
        int len = n;
        if (len + 16 < (int)sizeof(buf)) {
            buf[len++] = 0xC0;
            buf[len++] = 0x0C;
            buf[len++] = 0x00;
            buf[len++] = 0x01;
            buf[len++] = 0x00;
            buf[len++] = 0x01;
            buf[len++] = 0x00;
            buf[len++] = 0x00;
            buf[len++] = 0x00;
            buf[len++] = 0x3C;
            buf[len++] = 0x00;
            buf[len++] = 0x04;
            buf[len++] = 192;
            buf[len++] = 168;
            buf[len++] = 4;
            buf[len++] = 1;
        }
        sendto(sock, buf, len, 0, reinterpret_cast<sockaddr*>(&from), fromlen);
    }
}

void PaintPortal(const char* reason) {
    DisplayClear(Rgb(12, 8, 6));
    DisplayText(8, 8, "SETUP", Rgb(240, 180, 70), 2);
    DisplayText(4, 36, "JOIN WIFI", Rgb(200, 180, 120), 1);
    DisplayText(4, 48, ap_name.c_str(), Rgb(120, 220, 90), 1);
    DisplayText(4, 64, "THEN OPEN", Rgb(200, 180, 120), 1);
    DisplayText(4, 76, "192.168.4.1", Rgb(120, 220, 90), 1);
    if (reason && reason[0]) {
        std::string line = reason;
        DisplayText(2, 96, line.substr(0, 21).c_str(), Rgb(240, 180, 70), 1);
        if (line.size() > 21) {
            DisplayText(2, 108, line.substr(21, 21).c_str(), Rgb(240, 180, 70), 1);
        }
    } else {
        DisplayText(4, 104, "ADD API KEY", Rgb(200, 180, 120), 1);
    }
    DisplayFlush();
}

}  // namespace

std::string WifiApName() { return ap_name; }

bool WifiIsConnected() { return connected; }

std::string WifiStatusText() { return status_text; }

bool WifiConnect(const DeviceSettings& settings, int timeout_ms) {
    if (!EnsureWifi()) {
        SetStatus("wifi failed to start");
        return false;
    }
    sta_reconnect = true;
    reconnect_backoff_ms = 1000;
    connected = false;
    if (wifi_events) {
        xEventGroupClearBits(wifi_events, kGotIpBit);
    }
    SetStatus("joining");
    ESP_LOGI(TAG, "joining '%s'", settings.wifi_ssid.c_str());

    esp_wifi_disconnect();
    esp_wifi_stop();
    sta_started = false;

    wifi_config_t sta = {};
    FillStaConfig(&sta, settings);
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_set_config(WIFI_IF_STA, &sta) != ESP_OK ||
        esp_wifi_start() != ESP_OK) {
        ESP_LOGE(TAG, "wifi start failed");
        SetStatus("wifi failed to start");
        return false;
    }
    ApplyRadioTweaks();
    ApplyTxPower();
    // STA_START also calls connect. Call again if the event already fired.
    if (sta_started) {
        esp_wifi_connect();
    }

    EventBits_t bits = xEventGroupWaitBits(wifi_events, kGotIpBit, pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(timeout_ms));
    bool ok = (bits & kGotIpBit) != 0;
    ESP_LOGI(TAG, "join %s: %s", ok ? "ok" : "failed", status_text.c_str());
    return ok;
}

void WifiStartSetupPortal(const DeviceSettings& current) {
    if (!EnsureWifi()) {
        ESP_LOGE(TAG, "setup portal cannot start wifi");
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    sta_reconnect = false;
    connected = false;
    if (reconnect_timer) {
        esp_timer_stop(reconnect_timer);
    }
    pending = current;
    portal_saved = false;

    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    char name[32];
    snprintf(name, sizeof(name), "Grumbletone-%02X%02X", mac[4], mac[5]);
    ap_name = name;

    esp_wifi_disconnect();
    esp_wifi_stop();
    sta_started = false;

    wifi_config_t ap = {};
    strncpy(reinterpret_cast<char*>(ap.ap.ssid), ap_name.c_str(), sizeof(ap.ap.ssid) - 1);
    ap.ap.ssid_len = ap_name.size();
    ap.ap.channel = 1;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_OPEN;

    // APSTA keeps the setup network up while the station scans for 2.4 GHz SSIDs.
    if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK || esp_wifi_set_config(WIFI_IF_AP, &ap) != ESP_OK ||
        esp_wifi_start() != ESP_OK) {
        ESP_LOGE(TAG, "setup AP failed");
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    ApplyRadioTweaks();
    ApplyTxPower();
    ESP_LOGI(TAG, "setup AP %s", ap_name.c_str());
    PaintPortal(status_text == "online" || status_text == "not connected" ? "" : status_text.c_str());

    if (http_server == nullptr) {
        httpd_config_t http = HTTPD_DEFAULT_CONFIG();
        http.server_port = 80;
        http.stack_size = 12288;
        http.uri_match_fn = httpd_uri_match_wildcard;
        http.max_uri_handlers = 8;
        if (httpd_start(&http_server, &http) != ESP_OK) {
            ESP_LOGE(TAG, "setup http server failed");
            while (true) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
        httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = RootGet, .user_ctx = nullptr};
        httpd_uri_t save = {.uri = "/save", .method = HTTP_POST, .handler = SavePost, .user_ctx = nullptr};
        httpd_uri_t any = {.uri = "/*", .method = HTTP_GET, .handler = RedirectGet, .user_ctx = nullptr};
        httpd_register_uri_handler(http_server, &root);
        httpd_register_uri_handler(http_server, &save);
        httpd_register_uri_handler(http_server, &any);
    }
    if (!dns_started) {
        xTaskCreate(DnsTask, "dns", 4096, nullptr, 3, nullptr);
        dns_started = true;
    }

    while (!portal_saved) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
}
