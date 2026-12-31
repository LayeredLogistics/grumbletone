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

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define TAG "wifi"

namespace {

constexpr EventBits_t kGotIpBit = BIT0;
EventGroupHandle_t wifi_events = nullptr;
bool connected = false;
bool sta_reconnect = false;
int reconnect_backoff_ms = 1000;
esp_timer_handle_t reconnect_timer = nullptr;
std::string ap_name;
DeviceSettings pending;
bool portal_saved = false;

void ReconnectLater(void*) {
    if (sta_reconnect) {
        esp_wifi_connect();
    }
}

void ScheduleReconnect() {
    if (!sta_reconnect || reconnect_timer == nullptr) {
        return;
    }
    esp_timer_stop(reconnect_timer);
    esp_timer_start_once(reconnect_timer, static_cast<uint64_t>(reconnect_backoff_ms) * 1000);
    if (reconnect_backoff_ms < 8000) {
        reconnect_backoff_ms *= 2;
    }
}

void OnWifi(void*, esp_event_base_t base, int32_t id, void* data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (sta_reconnect) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        connected = false;
        ScheduleReconnect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        connected = true;
        reconnect_backoff_ms = 1000;
        if (wifi_events) {
            xEventGroupSetBits(wifi_events, kGotIpBit);
        }
        auto* event = static_cast<ip_event_got_ip_t*>(data);
        ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&event->ip_info.ip));
    }
}

void EnsureNetif() {
    static bool ready = false;
    if (ready) {
        return;
    }
    if (esp_netif_init() != ESP_OK) {
        ESP_LOGE(TAG, "netif init failed");
        return;
    }
    esp_err_t loop = esp_event_loop_create_default();
    if (loop != ESP_OK && loop != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event loop failed");
        return;
    }
    wifi_events = xEventGroupCreate();
    const esp_timer_create_args_t timer_args = {
        .callback = &ReconnectLater,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wifi_re",
        .skip_unhandled_events = true,
    };
    esp_timer_create(&timer_args, &reconnect_timer);
    ready = true;
}

std::string UrlDecode(const std::string& in) {
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '+') {
            out.push_back(' ');
        } else if (in[i] == '%' && i + 2 < in.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return 0;
            };
            out.push_back(static_cast<char>((hex(in[i + 1]) << 4) | hex(in[i + 2])));
            i += 2;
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

esp_err_t RootGet(httpd_req_t* req) {
    std::string page =
        "<!doctype html><html><head><meta name=viewport content='width=device-width'>"
        "<title>Grumbletone setup</title>"
        "<style>body{font-family:sans-serif;background:#1a120c;color:#f0d2a0;margin:24px}"
        "input,button{font-size:16px;width:100%;margin:6px 0;padding:8px;box-sizing:border-box}"
        "button{background:#c45a12;color:#fff;border:0}</style></head><body>"
        "<h1>Grumbletone</h1>"
        "<p>Enter Wi-Fi and a Gemini API key. The key stays in this device's flash. "
        "Use a dedicated key with a spending cap.</p>"
        "<form method=POST action=/save>"
        "<label>Wi-Fi name</label><input name=ssid value=\"" +
        HtmlEscape(pending.wifi_ssid) +
        "\">"
        "<label>Wi-Fi password</label><input name=pass type=password>"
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
    std::string ssid = FormValue(body, "ssid");
    std::string pass = FormValue(body, "pass");
    std::string key = FormValue(body, "key");
    std::string model = FormValue(body, "model");
    std::string drive_id = FormValue(body, "drvid");
    std::string drive_secret = FormValue(body, "drvsecret");
    std::string quiet_start = FormValue(body, "qstart");
    std::string quiet_end = FormValue(body, "qend");
    std::string ota_url = FormValue(body, "ota");
    if (ssid.empty()) {
        httpd_resp_sendstr(req, "Wi-Fi name is required.");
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
        // Answer every query with 192.168.4.1 so phones open the portal.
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

}  // namespace

std::string WifiApName() { return ap_name; }

bool WifiIsConnected() { return connected; }

bool WifiConnect(const DeviceSettings& settings, int timeout_ms) {
    EnsureNetif();
    if (wifi_events == nullptr) {
        return false;
    }
    sta_reconnect = true;
    reconnect_backoff_ms = 1000;
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&cfg) != ESP_OK) {
        ESP_LOGE(TAG, "wifi init failed");
        return false;
    }
    if (esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &OnWifi, nullptr) != ESP_OK ||
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &OnWifi, nullptr) != ESP_OK) {
        ESP_LOGE(TAG, "wifi handler register failed");
        return false;
    }

    wifi_config_t sta = {};
    strncpy(reinterpret_cast<char*>(sta.sta.ssid), settings.wifi_ssid.c_str(), sizeof(sta.sta.ssid) - 1);
    strncpy(reinterpret_cast<char*>(sta.sta.password), settings.wifi_pass.c_str(),
            sizeof(sta.sta.password) - 1);
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_set_config(WIFI_IF_STA, &sta) != ESP_OK ||
        esp_wifi_start() != ESP_OK) {
        ESP_LOGE(TAG, "wifi start failed");
        return false;
    }

    EventBits_t bits = xEventGroupWaitBits(wifi_events, kGotIpBit, pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(timeout_ms));
    return (bits & kGotIpBit) != 0;
}

void WifiStartSetupPortal(const DeviceSettings& current) {
    EnsureNetif();
    sta_reconnect = false;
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

    esp_netif_create_default_wifi_ap();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    // Wi-Fi may already be initialized if a previous connect attempt failed.
    esp_err_t init_err = esp_wifi_init(&cfg);
    if (init_err != ESP_OK && init_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "wifi init failed: %s", esp_err_to_name(init_err));
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    esp_wifi_stop();

    wifi_config_t ap = {};
    strncpy(reinterpret_cast<char*>(ap.ap.ssid), ap_name.c_str(), sizeof(ap.ap.ssid) - 1);
    ap.ap.ssid_len = ap_name.size();
    ap.ap.channel = 1;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_OPEN;
    if (esp_wifi_set_mode(WIFI_MODE_AP) != ESP_OK || esp_wifi_set_config(WIFI_IF_AP, &ap) != ESP_OK ||
        esp_wifi_start() != ESP_OK) {
        ESP_LOGE(TAG, "setup AP failed");
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    ESP_LOGI(TAG, "setup AP %s", ap_name.c_str());
    DisplayClear(Rgb(12, 8, 6));
    DisplayText(8, 8, "SETUP", Rgb(240, 180, 70), 2);
    DisplayText(4, 36, "JOIN WIFI", Rgb(200, 180, 120), 1);
    DisplayText(4, 48, ap_name.c_str(), Rgb(120, 220, 90), 1);
    DisplayText(4, 68, "THEN OPEN", Rgb(200, 180, 120), 1);
    DisplayText(4, 80, "192.168.4.1", Rgb(120, 220, 90), 1);
    DisplayText(4, 104, "ADD API KEY", Rgb(200, 180, 120), 1);
    DisplayFlush();

    httpd_config_t http = HTTPD_DEFAULT_CONFIG();
    http.server_port = 80;
    http.stack_size = 8192;
    http.uri_match_fn = httpd_uri_match_wildcard;
    httpd_handle_t server = nullptr;
    if (httpd_start(&server, &http) != ESP_OK) {
        ESP_LOGE(TAG, "setup http server failed");
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = RootGet, .user_ctx = nullptr};
    httpd_uri_t save = {.uri = "/save", .method = HTTP_POST, .handler = SavePost, .user_ctx = nullptr};
    httpd_uri_t any = {.uri = "/*", .method = HTTP_GET, .handler = RedirectGet, .user_ctx = nullptr};
    httpd_register_uri_handler(server, &root);
    httpd_register_uri_handler(server, &save);
    httpd_register_uri_handler(server, &any);

    xTaskCreate(DnsTask, "dns", 4096, nullptr, 3, nullptr);

    while (!portal_saved) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
}
