#include "wifi_portal.h"

#include "display.h"
#include "quiet.h"

#include "gemini_live/gemini_live.h"

#include <cJSON.h>
#include <esp_crt_bundle.h>
#include <esp_event.h>
#include <esp_http_client.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_netif_sntp.h>
#include <esp_heap_caps.h>
#include <esp_sntp.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lwip/dns.h>
#include <lwip/sockets.h>

#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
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
std::string gemini_status;
std::string latency_status;
bool clock_started = false;
bool sntp_synced = false;
ip_addr_t sta_dns_main = {};
ip_addr_t sta_dns_backup = {};
bool sta_dns_saved = false;
int last_reason = 0;
DeviceSettings pending;
bool portal_saved = false;
httpd_handle_t http_server = nullptr;
bool dns_started = false;
bool status_task_started = false;
bool scan_task_started = false;
volatile bool scan_request = false;
volatile bool scan_busy = false;
SemaphoreHandle_t scan_lock = nullptr;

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

void LogResolvers(const char* why) {
    const ip_addr_t* a = dns_getserver(0);
    const ip_addr_t* b = dns_getserver(1);
    esp_netif_t* def = esp_netif_get_default_netif();
    ESP_LOGI(TAG, "%s dns0=%s dns1=%s default=%s sta_saved=%d", why, a ? ipaddr_ntoa(a) : "-",
             b ? ipaddr_ntoa(b) : "-", def ? esp_netif_get_desc(def) : "-", sta_dns_saved ? 1 : 0);
}

void SnapshotStaDns() {
    const ip_addr_t* a = dns_getserver(0);
    const ip_addr_t* b = dns_getserver(1);
    if (a && !ip_addr_isany(a)) {
        sta_dns_main = *a;
        sta_dns_saved = true;
    }
    if (b && !ip_addr_isany(b)) {
        sta_dns_backup = *b;
    } else {
        sta_dns_backup = {};
    }
    LogResolvers("STA DNS saved");
}

void RestoreStaDns() {
    if (!sta_dns_saved) {
        return;
    }
    dns_setserver(0, &sta_dns_main);
    if (!ip_addr_isany(&sta_dns_backup)) {
        dns_setserver(1, &sta_dns_backup);
    }
    LogResolvers("STA DNS restored");
}

void PreferStaRoute() {
    if (sta_netif && connected) {
        esp_netif_set_default_netif(sta_netif);
    }
}

void PrepareUplink() {
    PreferStaRoute();
    RestoreStaDns();
    LogResolvers("uplink ready");
}

void OfferApDns() {
    if (ap_netif == nullptr) {
        return;
    }
    // Tell phones on the setup AP to use 192.168.4.1. Setting DNS on the AP
    // netif updates the DHCP offer only. It must not replace the STA resolver.
    esp_netif_dhcps_stop(ap_netif);
    uint8_t offer_dns = 0x02;  // OFFER_DNS
    esp_err_t opt = esp_netif_dhcps_option(ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER,
                                           &offer_dns, sizeof(offer_dns));
    esp_netif_dns_info_t dns = {};
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4.addr = ESP_IP4TOADDR(192, 168, 4, 1);
    esp_err_t set = esp_netif_set_dns_info(ap_netif, ESP_NETIF_DNS_MAIN, &dns);
    esp_err_t start = esp_netif_dhcps_start(ap_netif);
    ESP_LOGI(TAG, "AP DHCP DNS offer %s set %s start %s", esp_err_to_name(opt), esp_err_to_name(set),
             esp_err_to_name(start));
    RestoreStaDns();
    PreferStaRoute();
}

void StartClockService() {
    if (clock_started) {
        return;
    }
    setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
    tzset();
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    sntp.sync_cb = [](struct timeval*) {
        sntp_synced = true;
        QuietNoteClockSynced();
    };
    esp_err_t err = esp_netif_sntp_init(&sntp);
    ESP_LOGI(TAG, "SNTP start: %s", esp_err_to_name(err));
    clock_started = (err == ESP_OK || err == ESP_ERR_INVALID_STATE);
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
        SnapshotStaDns();
        PreferStaRoute();
        StartClockService();
        ApplyTxPower();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        connected = false;
        SetStatus("lost address");
        ESP_LOGW(TAG, "lost IP");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        auto* event = static_cast<wifi_event_ap_staconnected_t*>(data);
        if (event) {
            ESP_LOGI(TAG, "AP client joined " MACSTR " aid=%u", MAC2STR(event->mac), event->aid);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STADISCONNECTED) {
        auto* event = static_cast<wifi_event_ap_stadisconnected_t*>(data);
        if (event) {
            ESP_LOGW(TAG, "AP client left " MACSTR " reason=%u", MAC2STR(event->mac), event->reason);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_ASSIGNED_IP_TO_CLIENT) {
        auto* event = static_cast<ip_event_assigned_ip_to_client_t*>(data);
        if (event) {
            ESP_LOGI(TAG, "DHCP lease " IPSTR " to " MACSTR, IP2STR(&event->ip), MAC2STR(event->mac));
        }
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
            esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, &OnWifi, nullptr) != ESP_OK ||
            esp_event_handler_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT, &OnWifi, nullptr) !=
                ESP_OK) {
            ESP_LOGE(TAG, "wifi handler register failed");
            return false;
        }
        handlers_ready = true;
    }
    if (scan_lock == nullptr) {
        scan_lock = xSemaphoreCreateMutex();
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    ApplyRadioTweaks();
    wifi_ready = true;
    ESP_LOGI(TAG, "wifi stack ready");
    return wifi_events != nullptr;
}

std::string StripSecret(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (unsigned char c : in) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            continue;
        }
        out.push_back(static_cast<char>(c));
    }
    return out;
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
    wifi_scan_config_t scan = {};
    scan.show_hidden = false;
    scan.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    // Short dwell so a refresh while the setup AP is up does not drop phones.
    scan.scan_time.active.min = 20;
    scan.scan_time.active.max = 40;
    scan.scan_time.passive = 40;
    scan.home_chan_dwell_time = 40;
    ESP_LOGI(TAG, "scan start, dwell 20-40 ms");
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
    std::vector<ScanHit> found;
    if (count > 0 && esp_wifi_scan_get_ap_records(&count, records.data()) == ESP_OK) {
        for (uint16_t i = 0; i < count; ++i) {
            if (records[i].primary < 1 || records[i].primary > 11) {
                continue;
            }
            std::string ssid(reinterpret_cast<char*>(records[i].ssid));
            if (ssid.empty()) {
                continue;
            }
            bool replaced = false;
            for (auto& hit : found) {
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
                found.push_back({ssid, records[i].rssi, records[i].primary});
            }
            ESP_LOGI(TAG, "scan ssid='%s' rssi=%d ch=%d auth=%d", ssid.c_str(), records[i].rssi,
                     records[i].primary, records[i].authmode);
        }
    }
    std::sort(found.begin(), found.end(),
              [](const ScanHit& a, const ScanHit& b) { return a.rssi > b.rssi; });
    if (scan_lock) {
        xSemaphoreTake(scan_lock, portMAX_DELAY);
    }
    scan_hits = std::move(found);
    if (scan_lock) {
        xSemaphoreGive(scan_lock);
    }
    ESP_LOGI(TAG, "scan kept %u networks", static_cast<unsigned>(scan_hits.size()));
}

void ScanTask(void*) {
    while (true) {
        if (scan_request) {
            scan_request = false;
            scan_busy = true;
            RunScan();
            scan_busy = false;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void EnsureScanTask() {
    if (!scan_task_started) {
        xTaskCreate(ScanTask, "wifi_scan", 8192, nullptr, 3, nullptr);
        scan_task_started = true;
    }
}

void WaitForScan(int timeout_ms) {
    int waited = 0;
    while ((scan_request || scan_busy) && waited < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(50));
        waited += 50;
    }
    ESP_LOGI(TAG, "scan wait %s after %d ms", (scan_request || scan_busy) ? "timed out" : "done", waited);
}

void EnsureApNetwork() {
    if (ap_netif == nullptr) {
        ESP_LOGE(TAG, "AP netif missing");
        return;
    }
    for (int i = 0; i < 40 && !esp_netif_is_netif_up(ap_netif); ++i) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    ESP_LOGI(TAG, "AP netif %s", esp_netif_is_netif_up(ap_netif) ? "up" : "down");

    esp_netif_ip_info_t info = {};
    esp_netif_get_ip_info(ap_netif, &info);
    const uint32_t want = ESP_IP4TOADDR(192, 168, 4, 1);
    if (info.ip.addr != want) {
        ESP_LOGW(TAG, "AP address was " IPSTR ", setting 192.168.4.1", IP2STR(&info.ip));
        esp_netif_dhcps_stop(ap_netif);
        info.ip.addr = want;
        info.gw.addr = want;
        info.netmask.addr = ESP_IP4TOADDR(255, 255, 255, 0);
        esp_err_t set_err = esp_netif_set_ip_info(ap_netif, &info);
        ESP_LOGI(TAG, "AP address set %s", esp_err_to_name(set_err));
    }

    esp_netif_dhcp_status_t dhcp = ESP_NETIF_DHCP_INIT;
    if (esp_netif_dhcps_get_status(ap_netif, &dhcp) == ESP_OK && dhcp != ESP_NETIF_DHCP_STARTED) {
        esp_err_t dhcp_err = esp_netif_dhcps_start(ap_netif);
        ESP_LOGI(TAG, "DHCP start %s", esp_err_to_name(dhcp_err));
        esp_netif_dhcps_get_status(ap_netif, &dhcp);
    }
    esp_netif_get_ip_info(ap_netif, &info);
    ESP_LOGI(TAG, "setup AP %s address " IPSTR " gw " IPSTR " dhcp %d", ap_name.c_str(), IP2STR(&info.ip),
             IP2STR(&info.gw), static_cast<int>(dhcp));
    OfferApDns();
}

std::vector<ScanHit> CachedScan() {
    std::vector<ScanHit> copy;
    if (scan_lock) {
        xSemaphoreTake(scan_lock, portMAX_DELAY);
    }
    copy = scan_hits;
    if (scan_lock) {
        xSemaphoreGive(scan_lock);
    }
    return copy;
}

void LogRequest(httpd_req_t* req) {
    ESP_LOGI(TAG, "http %s %s", req->method == HTTP_GET ? "GET" : "POST", req->uri);
}

esp_err_t RootGet(httpd_req_t* req) {
    LogRequest(req);
    std::string pick = Trim(QueryValue(req, "pick"));
    if (!pick.empty() && pick.size() <= kMaxSsid) {
        pending.wifi_ssid = pick;
    }
    if (QueryValue(req, "scan") == "1") {
        scan_request = true;
    }
    bool scanning = scan_busy || scan_request;
    std::vector<ScanHit> hits = CachedScan();

    std::string page =
        "<!doctype html><html><head><meta name=viewport content='width=device-width'>";
    if (scanning) {
        page += "<meta http-equiv=refresh content='2'>";
    }
    page +=
        "<title>Grumbletone setup</title>"
        "<style>body{font-family:sans-serif;background:#1a120c;color:#f0d2a0;margin:16px}"
        "input,button,select,textarea{font-size:16px;width:100%;margin:6px 0;padding:8px;box-sizing:border-box}"
        "textarea,.secret{font-family:monospace;font-size:14px;word-break:break-all}"
        "button{background:#c45a12;color:#fff;border:0}"
        "a{color:#9ddea0} .status,.mask{padding:8px;background:#2a1c12;margin:8px 0}"
        ".mask{font-family:monospace;font-size:14px}</style>"
        "<script>function tog(id){var e=document.getElementById(id);"
        "var h=e.getAttribute('data-hide')=='1';e.setAttribute('data-hide',h?'0':'1');"
        "if(e.type==='password'||e.type==='text'){e.type=h?'text':'password';}"
        "else{e.style.webkitTextSecurity=h?'none':'disc';}}</script></head><body>"
        "<h1>Grumbletone</h1>"
        "<div class=status>Status: " +
        HtmlEscape(status_text) +
        (gemini_status.empty() ? "" : ("<br>Gemini: " + HtmlEscape(gemini_status))) +
        (latency_status.empty() ? "" : ("<br>Latency: " + HtmlEscape(latency_status))) +
        "</div>"
        "<p>Pick a 2.4 GHz network, or type the name. Then enter the Wi-Fi password and a Gemini API key. "
        "The key stays in this device's flash.</p>"
        "<p><a href='/?scan=1'>Scan again</a></p><ul>";
    for (const auto& hit : hits) {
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
    if (hits.empty()) {
        page += scanning ? "<li>Scanning. The list refreshes by itself, or type the name below.</li>"
                         : "<li>No 2.4 GHz networks found. Type the name below.</li>";
    } else if (scanning) {
        page += "<li>Refreshing the list.</li>";
    }
    page +=
        "</ul><div class=mask>Saved Wi-Fi password: " +
        HtmlEscape(MaskSecret(pending.wifi_pass)) +
        "<br>Saved Gemini key: " + HtmlEscape(MaskSecret(pending.api_key)) +
        "<br>Saved Drive client id: " + HtmlEscape(MaskSecret(pending.drive_client_id)) +
        "<br>Saved Drive secret: " + HtmlEscape(MaskSecret(pending.drive_client_secret)) +
        "</div><form method=POST action=/save>"
        "<label>Wi-Fi name</label><input name=ssid maxlength=32 autocomplete=off autocapitalize=off "
        "spellcheck=false value=\"" +
        HtmlEscape(pending.wifi_ssid) +
        "\">"
        "<label>Wi-Fi password</label><input id=pass class=secret name=pass type=password maxlength=63 "
        "autocomplete=off autocapitalize=off spellcheck=false>"
        "<button type=button onclick=\"tog('pass')\">Show/Hide password</button>"
        "<label>Gemini API key</label><textarea id=key name=key rows=3 autocomplete=off autocapitalize=off "
        "spellcheck=false data-hide=0></textarea>"
        "<button type=button onclick=\"tog('key')\">Show/Hide key</button>"
        "<label>Live model id</label><input name=model autocomplete=off autocapitalize=off spellcheck=false value=\"" +
        HtmlEscape(pending.model.empty() ? "gemini-live-1" : pending.model) +
        "\">"
        "<label>Drive OAuth client id</label><textarea id=drvid name=drvid rows=2 autocomplete=off "
        "autocapitalize=off spellcheck=false data-hide=0></textarea>"
        "<button type=button onclick=\"tog('drvid')\">Show/Hide client id</button>"
        "<label>Drive OAuth client secret</label><textarea id=drvsecret name=drvsecret rows=2 autocomplete=off "
        "autocapitalize=off spellcheck=false data-hide=0></textarea>"
        "<button type=button onclick=\"tog('drvsecret')\">Show/Hide client secret</button>"
        "<label>Quiet hours start (0-23, America/New_York)</label><input name=qstart value=\"" +
        std::to_string(pending.quiet_start) +
        "\">"
        "<label>Quiet hours end (0-23)</label><input name=qend value=\"" +
        std::to_string(pending.quiet_end) +
        "\">"
        "<label>Firmware update URL (https)</label><input name=ota value=\"" +
        HtmlEscape(pending.ota_url) + "\">"
        "<button type=submit>Save</button></form>"
        "<form method=POST action=/test><button type=submit>Test Gemini key</button></form>"
        "<p>Leave a field blank to keep the value already stored. "
        "Test uses the saved key and needs Wi-Fi. The phone may need to rejoin if the channel changes. "
        "The Drive client must be a TVs and Limited Input devices client, with only the drive.file scope.</p>"
        "</body></html>";
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, page.c_str(), page.size());
}

esp_err_t SavePost(httpd_req_t* req) {
    LogRequest(req);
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
    std::string pass = Trim(FormValue(body, "pass"));
    std::string key = StripSecret(FormValue(body, "key"));
    std::string model = Trim(FormValue(body, "model"));
    std::string drive_id = StripSecret(FormValue(body, "drvid"));
    std::string drive_secret = StripSecret(FormValue(body, "drvsecret"));
    std::string quiet_start = Trim(FormValue(body, "qstart"));
    std::string quiet_end = Trim(FormValue(body, "qend"));
    std::string ota_url = Trim(FormValue(body, "ota"));
    ESP_LOGI(TAG, "portal save ssid='%s' ssid_len=%u pass_len=%u key_len=%u", ssid.c_str(),
             static_cast<unsigned>(ssid.size()), static_cast<unsigned>(pass.size()),
             static_cast<unsigned>(key.size()));
    if (ssid.empty()) {
        ssid = pending.wifi_ssid;
    }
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
    ESP_LOGI(TAG, "NVS saved ssid='%s' pass_len=%u key_len=%u", check.wifi_ssid.c_str(),
             static_cast<unsigned>(check.wifi_pass.size()), static_cast<unsigned>(check.api_key.size()));
    pending = check;
    std::string page =
        "<!doctype html><html><head><meta name=viewport content='width=device-width'>"
        "<title>Saved</title>"
        "<style>body{font-family:sans-serif;background:#1a120c;color:#f0d2a0;margin:16px}"
        "button{font-size:16px;width:100%;margin:6px 0;padding:8px;background:#c45a12;color:#fff;border:0}"
        ".mask{font-family:monospace;font-size:14px;padding:8px;background:#2a1c12}</style></head><body>"
        "<h1>Saved</h1><div class=mask>Wi-Fi password: " +
        HtmlEscape(MaskSecret(check.wifi_pass)) + "<br>Gemini key: " + HtmlEscape(MaskSecret(check.api_key)) +
        "<br>Drive client id: " + HtmlEscape(MaskSecret(check.drive_client_id)) +
        "<br>Drive secret: " + HtmlEscape(MaskSecret(check.drive_client_secret)) +
        "</div><p>These are the first 4 and last 4 characters, plus the length.</p>"
        "<form method=POST action=/test><button type=submit>Test Gemini key</button></form>"
        "<form method=POST action=/reboot><button type=submit>Reboot</button></form>"
        "<p><a href='/'>Back to setup</a></p></body></html>";
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, page.c_str(), page.size());
}

bool BringStaUpForTest() {
    if (connected) {
        PrepareUplink();
        return true;
    }
    DeviceSettings use = pending.wifi_ssid.empty() ? LoadSettings() : pending;
    if (use.wifi_ssid.empty()) {
        SetStatus("no Wi-Fi name saved");
        return false;
    }
    if (!EnsureWifi()) {
        return false;
    }
    wifi_mode_t mode = WIFI_MODE_NULL;
    esp_wifi_get_mode(&mode);
    if (mode != WIFI_MODE_APSTA && mode != WIFI_MODE_STA) {
        esp_wifi_set_mode(http_server ? WIFI_MODE_APSTA : WIFI_MODE_STA);
    }
    wifi_config_t sta = {};
    FillStaConfig(&sta, use);
    if (esp_wifi_set_config(WIFI_IF_STA, &sta) != ESP_OK) {
        SetStatus("wifi failed to start");
        return false;
    }
    if (wifi_events) {
        xEventGroupClearBits(wifi_events, kGotIpBit);
    }
    sta_reconnect = true;
    ESP_LOGI(TAG, "test join '%s'", use.wifi_ssid.c_str());
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "test connect: %s", esp_err_to_name(err));
    }
    EventBits_t bits = xEventGroupWaitBits(wifi_events, kGotIpBit, pdFALSE, pdFALSE, pdMS_TO_TICKS(15000));
    sta_reconnect = http_server == nullptr;
    bool ok = (bits & kGotIpBit) != 0;
    if (ok) {
        PrepareUplink();
    }
    return ok;
}

std::string CheckGeminiKey(const std::string& api_key) {
    if (api_key.empty()) {
        return "No Gemini key is saved.";
    }
    if (!BringStaUpForTest()) {
        return std::string("Wi-Fi is not up. ") + status_text;
    }
    PrepareUplink();
    std::string clock = gemini_live::ClockStatusLine();
    if (!WifiEnsureClock(15000)) {
        char buf[120];
        snprintf(buf, sizeof(buf), "SNTP timeout, %s. TLS cannot check certs.",
                 gemini_live::ClockStatusLine().c_str());
        gemini_status = buf;
        ESP_LOGE(TAG, "%s", buf);
        return buf;
    }
    clock = std::string("SNTP ") + (sntp_synced ? "synced, " : "time set, ") +
            gemini_live::ClockStatusLine();
    ESP_LOGI(TAG, "%s", clock.c_str());
    std::string link = gemini_live::ProbeGeminiLink();
    if (!link.empty()) {
        std::string report = clock + "\n" + link;
        gemini_status = report;
        ESP_LOGE(TAG, "Gemini test: %s", report.c_str());
        return report;
    }

    auto http_get = [&](const std::string& url, int* status_out, std::string* body_out) -> std::string {
        esp_http_client_config_t cfg = {};
        cfg.url = url.c_str();
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        cfg.timeout_ms = 12000;
        cfg.method = HTTP_METHOD_GET;
        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (client == nullptr) {
            return "Could not start the key check.";
        }
        esp_http_client_set_header(client, "x-goog-api-key", api_key.c_str());
        esp_err_t err = esp_http_client_open(client, 0);
        if (err != ESP_OK) {
            int tls_code = 0;
            int tls_flags = 0;
            esp_http_client_get_and_clear_last_tls_error(client, &tls_code, &tls_flags);
            int sock_errno = esp_http_client_get_errno(client);
            esp_http_client_cleanup(client);
            ESP_LOGW(TAG, "Gemini HTTP open failed: %s tls=-0x%x flags=0x%x errno=%d unix=%ld",
                     esp_err_to_name(err), tls_code < 0 ? -tls_code : tls_code, tls_flags, sock_errno,
                     static_cast<long>(time(nullptr)));
            std::string link = gemini_live::ProbeGeminiLink();
            if (!link.empty()) {
                return link;
            }
            char buf[120];
            snprintf(buf, sizeof(buf), "HTTP open %s tls=-0x%x flags=0x%x errno=%d",
                     esp_err_to_name(err), tls_code < 0 ? -tls_code : tls_code, tls_flags, sock_errno);
            return buf;
        }
        esp_http_client_fetch_headers(client);
        int status = esp_http_client_get_status_code(client);
        std::string body;
        char chunk[128];
        while (body.size() < 768) {
            int n = esp_http_client_read(client, chunk, sizeof(chunk));
            if (n <= 0) {
                break;
            }
            body.append(chunk, n);
        }
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        *status_out = status;
        *body_out = body;
        ESP_LOGI(TAG, "Gemini HTTP %d body=%s", status, body.substr(0, 180).c_str());
        return {};
    };

    auto google_msg = [](const std::string& body) {
        cJSON* root = cJSON_Parse(body.c_str());
        if (root == nullptr) {
            return body.substr(0, 96);
        }
        std::string msg;
        const cJSON* err = cJSON_GetObjectItem(root, "error");
        const cJSON* message = err ? cJSON_GetObjectItem(err, "message") : nullptr;
        if (cJSON_IsString(message) && message->valuestring) {
            msg = message->valuestring;
        } else {
            msg = body.substr(0, 96);
        }
        cJSON_Delete(root);
        if (msg.size() > 96) {
            msg.resize(96);
        }
        return msg;
    };

    int status = 0;
    std::string body;
    std::string open_err = http_get("https://generativelanguage.googleapis.com/v1beta/models?pageSize=1",
                                    &status, &body);
    std::string report;
    if (!open_err.empty()) {
        report = "key failed: " + open_err;
        gemini_status = report;
        return report;
    }
    if (status != 200) {
        char buf[140];
        snprintf(buf, sizeof(buf), "key failed: HTTP %d %s", status, google_msg(body).c_str());
        report = buf;
        gemini_status = report;
        return report;
    }
    report = clock + "\nlink OK\nkey OK";

    std::string model = pending.model.empty() ? LoadSettings().model : pending.model;
    if (model.empty()) {
        model = "gemini-live-1";
    }
    if (model.rfind("models/", 0) == 0) {
        model = model.substr(7);
    }
    status = 0;
    body.clear();
    open_err = http_get("https://generativelanguage.googleapis.com/v1beta/models/" + model, &status, &body);
    if (!open_err.empty()) {
        report += "\nmodel failed: " + open_err;
        gemini_status = report;
        return report;
    }
    if (status != 200) {
        char buf[140];
        snprintf(buf, sizeof(buf), "model failed: HTTP %d %s", status, google_msg(body).c_str());
        report += "\n";
        report += buf;
        gemini_status = report;
        return report;
    }
    report += "\nmodel OK";

    std::string live = gemini_live::ProbeLiveSocket(api_key, model);
    if (live.empty()) {
        report += "\nLive socket OK";
    } else {
        report += "\nLive socket failed: " + live;
    }
    gemini_status = report;
    ESP_LOGI(TAG, "Gemini test: %s", report.c_str());
    return report;
}

struct KeyTestJob {
    std::string key;
    std::string result;
    SemaphoreHandle_t done = nullptr;
};

void KeyTestTask(void* arg) {
    auto* job = static_cast<KeyTestJob*>(arg);
    job->result = CheckGeminiKey(job->key);
    xSemaphoreGive(job->done);
    vTaskDelete(nullptr);
}

std::string RunKeyTest(const std::string& key) {
    static KeyTestJob job;
    static bool busy = false;
    if (busy) {
        return "A key check is already running.";
    }
    busy = true;
    job.key = key;
    job.result.clear();
    job.done = xSemaphoreCreateBinary();
    if (job.done == nullptr) {
        busy = false;
        return "Could not start the key check.";
    }
    if (xTaskCreate(KeyTestTask, "keytest", 20480, &job, 4, nullptr) != pdPASS) {
        vSemaphoreDelete(job.done);
        job.done = nullptr;
        busy = false;
        return "Could not start the key check.";
    }
    std::string result = "The key check timed out.";
    if (xSemaphoreTake(job.done, pdMS_TO_TICKS(110000)) == pdTRUE) {
        result = job.result;
        vSemaphoreDelete(job.done);
        job.done = nullptr;
        busy = false;
    }
    return result;
}

esp_err_t TestPost(httpd_req_t* req) {
    LogRequest(req);
    if (req->content_len > 0) {
        char discard[64];
        int left = req->content_len;
        while (left > 0) {
            int n = httpd_req_recv(req, discard, left > (int)sizeof(discard) ? (int)sizeof(discard) : left);
            if (n <= 0) {
                break;
            }
            left -= n;
        }
    }
    std::string key = pending.api_key.empty() ? LoadSettings().api_key : pending.api_key;
    std::string result = RunKeyTest(key);
    std::string page =
        "<!doctype html><html><head><meta name=viewport content='width=device-width'>"
        "<title>Key test</title>"
        "<style>body{font-family:sans-serif;background:#1a120c;color:#f0d2a0;margin:16px}"
        "a{color:#9ddea0} .mask{font-family:monospace;padding:8px;background:#2a1c12}</style></head><body>"
        "<h1>Key test</h1><div class=mask>" +
        HtmlEscape(MaskSecret(key)) + "</div><p>" +
        HtmlEscape(std::string(sntp_synced ? "SNTP synced. " : "SNTP not synced. ") +
                   gemini_live::ClockStatusLine()) +
        "</p><p>";
    std::string html_result = HtmlEscape(result);
    for (size_t i = 0; i < html_result.size(); ++i) {
        if (html_result[i] == '\n') {
            page += "<br>";
        } else {
            page.push_back(html_result[i]);
        }
    }
    page += "</p><p><a href='/'>Back to setup</a></p></body></html>";
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, page.c_str(), page.size());
}

esp_err_t RebootPost(httpd_req_t* req) {
    LogRequest(req);
    portal_saved = true;
    httpd_resp_sendstr(req, "Rebooting.");
    return ESP_OK;
}

void StatusTask(void*) {
    while (true) {
        wifi_mode_t mode = WIFI_MODE_NULL;
        if (wifi_ready) {
            esp_wifi_get_mode(&mode);
        }
        esp_netif_ip_info_t ap_ip = {};
        if (ap_netif) {
            esp_netif_get_ip_info(ap_netif, &ap_ip);
        }
        int clients = 0;
        wifi_sta_list_t list = {};
        if (wifi_ready && esp_wifi_ap_get_sta_list(&list) == ESP_OK) {
            clients = list.num;
        }
        ESP_LOGI(TAG,
                 "st mode=%d ap=" IPSTR " clients=%d httpd=%d sta=%d reason=%d %s unix=%ld sntp=%d internal=%u largest=%u",
                 static_cast<int>(mode), IP2STR(&ap_ip.ip), clients, http_server ? 1 : 0,
                 connected ? 1 : 0, last_reason, status_text.c_str(), static_cast<long>(time(nullptr)),
                 sntp_synced ? 1 : 0,
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                 static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
        if (!latency_status.empty()) {
            ESP_LOGI(TAG, "latency %s", latency_status.c_str());
        }
        LogResolvers("status");
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

esp_err_t RedirectGet(httpd_req_t* req) {
    LogRequest(req);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, nullptr, 0);
}

esp_err_t CaptiveGet(httpd_req_t* req) {
    return RedirectGet(req);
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
    addr.sin_addr.s_addr = htonl(ESP_IP4TOADDR(192, 168, 4, 1));
    if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "captive DNS bind failed");
        close(sock);
        vTaskDelete(nullptr);
        return;
    }
    ESP_LOGI(TAG, "captive DNS up on 192.168.4.1 only");
    uint8_t buf[512];
    while (true) {
        sockaddr_in from = {};
        socklen_t fromlen = sizeof(from);
        int n = recvfrom(sock, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromlen);
        if (n < 12) {
            continue;
        }
        // Answer only phones on the setup subnet. The radio's own lookups must
        // never be rewritten to 192.168.4.1.
        uint32_t src = ntohl(from.sin_addr.s_addr);
        if ((src & 0xFFFFFF00u) != 0xC0A80400u || src == 0xC0A80401u) {
            continue;
        }
        // Walk the question name so AAAA queries are not answered with an IPv4 record.
        int q = 12;
        while (q < n && buf[q] != 0) {
            q += buf[q] + 1;
        }
        uint16_t qtype = 0;
        if (q + 4 < n) {
            qtype = static_cast<uint16_t>((buf[q + 1] << 8) | buf[q + 2]);
        }
        buf[2] = 0x81;
        buf[3] = 0x80;
        buf[6] = 0;
        buf[7] = 0;
        int len = n;
        if (qtype == 1 && len + 16 < (int)sizeof(buf)) {
            buf[7] = 1;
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

void WifiStartStatusLog() {
    if (!status_task_started) {
        xTaskCreate(StatusTask, "wifi_st", 4096, nullptr, 2, nullptr);
        status_task_started = true;
    }
}

std::string WifiTestGeminiKey(const std::string& api_key) { return RunKeyTest(StripSecret(api_key)); }

void WifiNoteGeminiStatus(const std::string& text) { gemini_status = text; }

void WifiNoteLatency(const std::string& text) { latency_status = text; }

void WifiHoldRadioAwake() {
    if (!wifi_ready) {
        return;
    }
    esp_err_t err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "power save off: %s", esp_err_to_name(err));
    }
}

bool WifiEnsureClock(int timeout_ms) {
    PrepareUplink();
    StartClockService();
    if (time(nullptr) >= 1767225600) {
        sntp_synced = true;
        QuietNoteClockSynced();
        ESP_LOGI(TAG, "clock ready unix=%ld", static_cast<long>(time(nullptr)));
        return true;
    }
    ESP_LOGI(TAG, "waiting for SNTP, unix=%ld", static_cast<long>(time(nullptr)));
    esp_netif_sntp_sync_wait(pdMS_TO_TICKS(timeout_ms));
    if (time(nullptr) < 1767225600) {
        ESP_LOGW(TAG, "SNTP pool.ntp.org timed out, trying 216.239.35.0");
        esp_sntp_setservername(0, "216.239.35.0");
        esp_sntp_restart();
        esp_netif_sntp_sync_wait(pdMS_TO_TICKS(timeout_ms));
    }
    bool ok = time(nullptr) >= 1767225600;
    if (ok) {
        sntp_synced = true;
        QuietNoteClockSynced();
        ESP_LOGI(TAG, "clock synced unix=%ld", static_cast<long>(time(nullptr)));
    } else {
        ESP_LOGE(TAG, "SNTP timeout, clock still unix=%ld", static_cast<long>(time(nullptr)));
    }
    return ok;
}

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

    // Scan before the setup AP is up. A scan inside the page handler hops off
    // channel 1 and the phone never gets a response.
    EnsureScanTask();
    if (esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK && esp_wifi_start() == ESP_OK) {
        scan_request = true;
        WaitForScan(6000);
        esp_wifi_stop();
        sta_started = false;
    } else {
        ESP_LOGW(TAG, "pre-AP scan skipped");
    }

    wifi_config_t ap = {};
    strncpy(reinterpret_cast<char*>(ap.ap.ssid), ap_name.c_str(), sizeof(ap.ap.ssid) - 1);
    ap.ap.ssid_len = ap_name.size();
    ap.ap.channel = 1;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_OPEN;

    ESP_LOGI(TAG, "before AP internal free=%u largest=%u",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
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
    wifi_mode_t mode = WIFI_MODE_NULL;
    esp_wifi_get_mode(&mode);
    ESP_LOGI(TAG, "setup wifi mode %d", static_cast<int>(mode));
    EnsureApNetwork();
    PaintPortal(status_text == "online" || status_text == "not connected" ? "" : status_text.c_str());

    if (http_server == nullptr) {
        httpd_config_t http = HTTPD_DEFAULT_CONFIG();
        http.server_port = 80;
        http.stack_size = 12288;
        http.max_uri_handlers = 16;
        http.max_open_sockets = 7;
        http.lru_purge_enable = true;
        http.uri_match_fn = httpd_uri_match_wildcard;
        if (httpd_start(&http_server, &http) != ESP_OK) {
            ESP_LOGE(TAG, "setup http server failed");
            while (true) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
        httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = RootGet, .user_ctx = nullptr};
        httpd_uri_t save = {.uri = "/save", .method = HTTP_POST, .handler = SavePost, .user_ctx = nullptr};
        const char* captive_paths[] = {"/generate_204", "/gen_204", "/hotspot-detect.html",
                                       "/connecttest.txt", "/ncsi.txt"};
        httpd_uri_t test = {.uri = "/test", .method = HTTP_POST, .handler = TestPost, .user_ctx = nullptr};
        httpd_uri_t reboot = {.uri = "/reboot", .method = HTTP_POST, .handler = RebootPost, .user_ctx = nullptr};
        httpd_register_uri_handler(http_server, &root);
        httpd_register_uri_handler(http_server, &save);
        httpd_register_uri_handler(http_server, &test);
        httpd_register_uri_handler(http_server, &reboot);
        for (const char* path : captive_paths) {
            httpd_uri_t captive = {
                .uri = path, .method = HTTP_GET, .handler = CaptiveGet, .user_ctx = nullptr};
            httpd_register_uri_handler(http_server, &captive);
        }
        httpd_uri_t any = {.uri = "/*", .method = HTTP_GET, .handler = RedirectGet, .user_ctx = nullptr};
        httpd_register_uri_handler(http_server, &any);
        ESP_LOGI(TAG, "httpd listening on 192.168.4.1:80");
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
