#include "gemini_live/gemini_live.h"

#include <sdkconfig.h>

#include <cJSON.h>
#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_tls.h>
#include <esp_tls_errors.h>
#include <esp_websocket_client.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <lwip/dns.h>
#include <lwip/inet.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#include <mbedtls/base64.h>
#include <mbedtls/error.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <errno.h>
#include <string>
#include <vector>

#define TAG "gemini_live"

extern "C" const uint8_t _binary_x509_crt_bundle_start[];
extern "C" const uint8_t _binary_x509_crt_bundle_end[];

namespace gemini_live {
namespace {

constexpr const char* kGeminiHost = "generativelanguage.googleapis.com";
constexpr const char* kEndpoint =
    "wss://generativelanguage.googleapis.com/ws/"
    "google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent";
// Certificate date checks are on. 2026-01-01 is late enough that an unset
// clock (near 1970) cannot pass, and a synced clock in 2026 or later can.
constexpr time_t kClockReadyUnix = 1767225600;

constexpr EventBits_t kSetupDoneBit = BIT0;
constexpr EventBits_t kSetupFailBit = BIT1;
constexpr size_t kRxCap = 192 * 1024;
constexpr size_t kPcmCap = 160 * 1024;
constexpr size_t kUplinkBatchSamples = 16000 * 60 / 1000;  // 60 ms
constexpr int kWsBufferBytes = 32 * 1024;
constexpr int kSetupTimeoutMs = 12000;
constexpr int64_t kIdleCloseUs = 90LL * 1000 * 1000;
constexpr int64_t kResumeMaxAgeUs = 90LL * 60 * 1000 * 1000;

std::string Base64Encode(const uint8_t* data, size_t len) {
    size_t out_len = 0;
    mbedtls_base64_encode(nullptr, 0, &out_len, data, len);
    std::string out(out_len, '\0');
    if (out_len == 0) {
        return {};
    }
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(out.data()), out.size(),
                              &out_len, data, len) != 0) {
        return {};
    }
    out.resize(out_len);
    return out;
}

const char* SkipJsonSpace(const char* p, const char* end) {
    while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
        ++p;
    }
    return p;
}

// Copy a JSON string value, handling the escapes Live actually emits.
bool ReadJsonString(const char* quote, const char* end, std::string* out, const char** after) {
    if (quote >= end || *quote != '"') {
        return false;
    }
    const char* p = quote + 1;
    out->clear();
    while (p < end) {
        char c = *p++;
        if (c == '"') {
            if (after) {
                *after = p;
            }
            return true;
        }
        if (c == '\\' && p < end) {
            char e = *p++;
            if (e == 'n') {
                out->push_back('\n');
            } else if (e == 't') {
                out->push_back('\t');
            } else {
                out->push_back(e);
            }
            continue;
        }
        out->push_back(c);
    }
    return false;
}

const char* FindJsonKey(const char* json, size_t len, const char* key) {
    if (json == nullptr || key == nullptr) {
        return nullptr;
    }
    std::string needle = std::string("\"") + key + "\"";
    const char* end = json + len;
    const char* p = json;
    while (p < end) {
        const char* hit = static_cast<const char*>(memmem(p, static_cast<size_t>(end - p), needle.data(),
                                                          needle.size()));
        if (hit == nullptr) {
            return nullptr;
        }
        const char* colon = SkipJsonSpace(hit + needle.size(), end);
        if (colon < end && *colon == ':') {
            return SkipJsonSpace(colon + 1, end);
        }
        p = hit + 1;
    }
    return nullptr;
}

bool JsonKeyTrue(const char* json, size_t len, const char* key) {
    const char* value = FindJsonKey(json, len, key);
    return value != nullptr && static_cast<size_t>((json + len) - value) >= 4 &&
           strncmp(value, "true", 4) == 0;
}

bool JsonKeyString(const char* json, size_t len, const char* key, std::string* out) {
    const char* value = FindJsonKey(json, len, key);
    if (value == nullptr) {
        return false;
    }
    return ReadJsonString(value, json + len, out, nullptr);
}

// Pull every inlineData.data blob without building a cJSON tree. Audio frames
// are tens of kilobytes; parsing them as JSON copies the base64 again and
// stalls the websocket task.
int ForEachInlineAudio(const char* json, size_t len,
                       void (*fn)(const char* b64, size_t b64_len, void* ctx), void* ctx) {
    const char* end = json + len;
    const char* p = json;
    int found = 0;
    while (p < end) {
        const char* hit = static_cast<const char*>(
            memmem(p, static_cast<size_t>(end - p), "\"inlineData\"", 12));
        if (hit == nullptr) {
            break;
        }
        const char* data_key = static_cast<const char*>(
            memmem(hit, static_cast<size_t>(end - hit), "\"data\"", 6));
        if (data_key == nullptr) {
            break;
        }
        const char* value = SkipJsonSpace(data_key + 6, end);
        if (value < end && *value == ':') {
            value = SkipJsonSpace(value + 1, end);
        }
        if (value >= end || *value != '"') {
            p = hit + 12;
            continue;
        }
        const char* b64 = value + 1;
        const char* q = b64;
        while (q < end && *q != '"') {
            if (*q == '\\' && q + 1 < end) {
                q += 2;
            } else {
                ++q;
            }
        }
        if (q >= end) {
            break;
        }
        fn(b64, static_cast<size_t>(q - b64), ctx);
        found++;
        p = q + 1;
    }
    return found;
}

bool ExtractTranscript(const char* json, size_t len, const char* object_key, std::string* text) {
    const char* obj = FindJsonKey(json, len, object_key);
    if (obj == nullptr) {
        return false;
    }
    // The transcript object is small. Search only a short window after the key.
    size_t window = static_cast<size_t>((json + len) - obj);
    if (window > 512) {
        window = 512;
    }
    return JsonKeyString(obj, window, "text", text) && !text->empty();
}

std::string Truncate(const std::string& text, size_t max) {
    if (text.size() <= max) {
        return text;
    }
    return text.substr(0, max);
}

std::string GoogleJsonMessage(const std::string& body) {
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        return Truncate(body, 96);
    }
    std::string msg;
    const cJSON* err = cJSON_GetObjectItem(root, "error");
    const cJSON* message = err ? cJSON_GetObjectItem(err, "message") : nullptr;
    if (!cJSON_IsString(message)) {
        message = cJSON_GetObjectItem(root, "message");
    }
    if (cJSON_IsString(message) && message->valuestring) {
        msg = message->valuestring;
    } else {
        msg = Truncate(body, 96);
    }
    cJSON_Delete(root);
    return Truncate(msg, 96);
}

bool ClockReady() {
    return time(nullptr) >= kClockReadyUnix;
}

std::string ClockLine() {
    time_t now = time(nullptr);
    char buf[72];
    snprintf(buf, sizeof(buf), "unix=%ld %s", static_cast<long>(now),
             now >= kClockReadyUnix ? "clock set" : "clock not set");
    return buf;
}

bool WaitForClock(int timeout_ms) {
    if (ClockReady()) {
        return true;
    }
    ESP_LOGW(TAG, "clock is %ld, waiting for SNTP before TLS", static_cast<long>(time(nullptr)));
    int waited = 0;
    while (waited < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(200));
        waited += 200;
        if (ClockReady()) {
            ESP_LOGI(TAG, "clock synced, unix=%ld", static_cast<long>(time(nullptr)));
            return true;
        }
    }
    ESP_LOGE(TAG, "SNTP timeout, clock still %ld after %d ms; TLS cert check will fail",
             static_cast<long>(time(nullptr)), timeout_ms);
    return ClockReady();
}

// Real mbedTLS verify flags are a small bitmask. A value with high bits set is
// not a verify result. The websocket client can post ERROR before it copies
// the TLS flags, and that leftover word has shown up as a DRAM address.
bool CertFlagsPlausible(int flags) {
    if (flags <= 0) {
        return false;
    }
    constexpr uint32_t kKnown = MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_REVOKED |
                                MBEDTLS_X509_BADCERT_CN_MISMATCH | MBEDTLS_X509_BADCERT_NOT_TRUSTED |
                                MBEDTLS_X509_BADCERT_MISSING | MBEDTLS_X509_BADCERT_SKIP_VERIFY |
                                MBEDTLS_X509_BADCERT_OTHER | MBEDTLS_X509_BADCERT_FUTURE |
                                MBEDTLS_X509_BADCERT_KEY_USAGE | MBEDTLS_X509_BADCERT_EXT_KEY_USAGE |
                                MBEDTLS_X509_BADCERT_NS_CERT_TYPE | MBEDTLS_X509_BADCERT_BAD_MD |
                                MBEDTLS_X509_BADCERT_BAD_PK | MBEDTLS_X509_BADCERT_BAD_KEY;
    return (static_cast<uint32_t>(flags) & ~kKnown) == 0;
}

std::string DescribeCertFlags(int flags) {
    std::string names;
    auto add = [&](int bit, const char* name) {
        if (flags & bit) {
            if (!names.empty()) {
                names += ",";
            }
            names += name;
        }
    };
    add(MBEDTLS_X509_BADCERT_EXPIRED, "EXPIRED");
    add(MBEDTLS_X509_BADCERT_FUTURE, "FUTURE");
    add(MBEDTLS_X509_BADCERT_NOT_TRUSTED, "NOT_TRUSTED");
    add(MBEDTLS_X509_BADCERT_CN_MISMATCH, "CN_MISMATCH");
    add(MBEDTLS_X509_BADCERT_REVOKED, "REVOKED");
    add(MBEDTLS_X509_BADCERT_MISSING, "MISSING");
    add(MBEDTLS_X509_BADCERT_BAD_MD, "BAD_MD");
    add(MBEDTLS_X509_BADCERT_BAD_PK, "BAD_PK");
    add(MBEDTLS_X509_BADCERT_BAD_KEY, "BAD_KEY");
    add(MBEDTLS_X509_BADCERT_KEY_USAGE, "KEY_USAGE");
    add(MBEDTLS_X509_BADCERT_EXT_KEY_USAGE, "EXT_KEY_USAGE");
    if (names.empty()) {
        names = "OTHER";
    }
    char buf[96];
    snprintf(buf, sizeof(buf), "flags=0x%x %s", flags, names.c_str());
    return buf;
}

std::string DnsServersText() {
    char buf[96];
    const ip_addr_t* a = dns_getserver(0);
    const ip_addr_t* b = dns_getserver(1);
    snprintf(buf, sizeof(buf), "dns0=%s dns1=%s", a ? ipaddr_ntoa(a) : "-", b ? ipaddr_ntoa(b) : "-");
    return buf;
}

void LogHeap(const char* when) {
    ESP_LOGI(TAG, "%s internal free=%u largest=%u psram free=%u", when,
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
}

bool BundleHas(const char* needle) {
    const size_t n = strlen(needle);
    const uint8_t* begin = _binary_x509_crt_bundle_start;
    const uint8_t* end = _binary_x509_crt_bundle_end;
    if (end <= begin || n == 0) {
        return false;
    }
    for (const uint8_t* p = begin; p + n <= end; ++p) {
        if (memcmp(p, needle, n) == 0) {
            return true;
        }
    }
    return false;
}

void LogCertBundle() {
    ESP_LOGI(TAG, "cert bundle GTS R1=%d R2=%d R3=%d R4=%d GlobalSign R4=%d cross_signed=%d",
             BundleHas("GTS Root R1") ? 1 : 0, BundleHas("GTS Root R2") ? 1 : 0,
             BundleHas("GTS Root R3") ? 1 : 0, BundleHas("GTS Root R4") ? 1 : 0,
             BundleHas("GlobalSign ECC Root CA - R4") ? 1 : 0,
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY
             1
#else
             0
#endif
    );
}

bool ResolveGemini(std::string* ip_out, std::string* err_out) {
    addrinfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    int gai = getaddrinfo(kGeminiHost, "443", &hints, &res);
    if (gai != 0 || res == nullptr) {
        ESP_LOGW(TAG, "DNS %s failed eai=%d %s", kGeminiHost, gai, DnsServersText().c_str());
        ip_addr_t google = {};
        ip_addr_t cloudflare = {};
        ipaddr_aton("8.8.8.8", &google);
        ipaddr_aton("1.1.1.1", &cloudflare);
        dns_setserver(0, &google);
        dns_setserver(1, &cloudflare);
        if (res) {
            freeaddrinfo(res);
            res = nullptr;
        }
        gai = getaddrinfo(kGeminiHost, "443", &hints, &res);
    }
    if (gai != 0 || res == nullptr || res->ai_addr == nullptr) {
        char buf[140];
        snprintf(buf, sizeof(buf), "DNS fail eai=%d %s", gai, DnsServersText().c_str());
        *err_out = buf;
        ESP_LOGE(TAG, "%s", err_out->c_str());
        if (res) {
            freeaddrinfo(res);
        }
        return false;
    }
    char ip[INET_ADDRSTRLEN] = {};
    auto* addr = reinterpret_cast<sockaddr_in*>(res->ai_addr);
    inet_ntoa_r(addr->sin_addr, ip, sizeof(ip));
    *ip_out = ip;
    ESP_LOGI(TAG, "DNS %s -> %s %s", kGeminiHost, ip, DnsServersText().c_str());
    freeaddrinfo(res);
    return true;
}

bool TcpGemini(const std::string& ip, std::string* err_out) {
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) {
        *err_out = "TCP fail no socket";
        return false;
    }
    timeval tv = {};
    tv.tv_sec = 8;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(443);
    inet_aton(ip.c_str(), &addr.sin_addr);
    int rc = connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    int saved = errno;
    close(sock);
    if (rc != 0) {
        char buf[80];
        snprintf(buf, sizeof(buf), "TCP fail errno=%d %s", saved, ip.c_str());
        *err_out = buf;
        ESP_LOGE(TAG, "%s", err_out->c_str());
        return false;
    }
    ESP_LOGI(TAG, "TCP %s:443 ok", ip.c_str());
    return true;
}

std::string TlsGemini() {
    LogHeap("TLS before");
    LogCertBundle();
    esp_tls_cfg_t cfg = {};
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 12000;
    cfg.addr_family = ESP_TLS_AF_INET;
    esp_tls_t* tls = esp_tls_init();
    if (tls == nullptr) {
        LogHeap("TLS after");
        return "TLS fail no memory";
    }
    int rc = esp_tls_conn_new_sync(kGeminiHost, strlen(kGeminiHost), 443, &cfg, tls);
    std::string err;
    if (rc != 1) {
        int stack = 0;
        int flags = 0;
        esp_tls_error_handle_t handle = nullptr;
        esp_err_t last = ESP_FAIL;
        if (esp_tls_get_error_handle(tls, &handle) == ESP_OK && handle != nullptr) {
            last = esp_tls_get_and_clear_last_error(handle, &stack, &flags);
        }
        char buf[220];
        if (CertFlagsPlausible(flags)) {
            snprintf(buf, sizeof(buf), "TLS cert %s %s unix=%ld", DescribeCertFlags(flags).c_str(),
                     (flags & (MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE))
                         ? "clock"
                         : "bundle",
                     static_cast<long>(time(nullptr)));
        } else if (last == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
            snprintf(buf, sizeof(buf), "DNS fail TLS resolve %s", DnsServersText().c_str());
        } else if (last == ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST) {
            snprintf(buf, sizeof(buf), "TCP fail TLS connect errno=%d", errno);
        } else {
            char why[96] = {};
            mbedtls_strerror(stack, why, sizeof(why));
            snprintf(buf, sizeof(buf), "TLS fail mbedtls=-0x%x %s unix=%ld",
                     stack < 0 ? -stack : stack, why, static_cast<long>(time(nullptr)));
        }
        err = buf;
        ESP_LOGE(TAG, "%s stack=%d flags=0x%x", err.c_str(), stack, flags);
    } else {
        ESP_LOGI(TAG, "TLS handshake ok unix=%ld", static_cast<long>(time(nullptr)));
    }
    esp_tls_conn_destroy(tls);
    LogHeap("TLS after");
    return err;
}

std::string DescribeWsFailure(esp_websocket_event_data_t* data, int close_code,
                              const std::string& close_reason, int http_status,
                              const std::string& http_line) {
    char buf[220];
    if (data) {
        const auto& err = data->error_handle;
        ESP_LOGE(TAG,
                 "ws fail type=%d tls_esp=%s tls_stack=%d cert_flags=0x%x handshake=%d errno=%d close=%d reason=%s",
                 static_cast<int>(err.error_type), esp_err_to_name(err.esp_tls_last_esp_err),
                 err.esp_tls_stack_err, err.esp_tls_cert_verify_flags, err.esp_ws_handshake_status_code,
                 err.esp_transport_sock_errno, data->close_status_code, close_reason.c_str());
        if (err.esp_tls_last_esp_err == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
            return "DNS failed for Gemini";
        }
        if (CertFlagsPlausible(err.esp_tls_cert_verify_flags)) {
            snprintf(buf, sizeof(buf), "TLS cert %s unix=%ld",
                     DescribeCertFlags(err.esp_tls_cert_verify_flags).c_str(),
                     static_cast<long>(time(nullptr)));
            return buf;
        }
        if (err.error_type == WEBSOCKET_ERROR_TYPE_TCP_TRANSPORT ||
            err.esp_tls_last_esp_err == ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED) {
            char why[96] = {};
            if (err.esp_tls_stack_err != 0) {
                mbedtls_strerror(err.esp_tls_stack_err, why, sizeof(why));
            }
            snprintf(buf, sizeof(buf), "TLS fail mbedtls=-0x%x %s",
                     err.esp_tls_stack_err < 0 ? -err.esp_tls_stack_err : err.esp_tls_stack_err, why);
            return buf;
        }
        if (err.esp_ws_handshake_status_code > 0) {
            http_status = err.esp_ws_handshake_status_code;
        }
        if (data->close_status_code != 0) {
            close_code = data->close_status_code;
        }
    }
    if (http_status > 0 && http_status != 101) {
        snprintf(buf, sizeof(buf), "HTTP %d", http_status);
        std::string out = buf;
        if (!http_line.empty()) {
            out += " ";
            out += Truncate(http_line, 48);
        }
        return out;
    }
    if (close_code != 0) {
        snprintf(buf, sizeof(buf), "Live close %d", close_code);
        std::string out = buf;
        if (!close_reason.empty()) {
            out += " ";
            out += Truncate(close_reason, 48);
        }
        return out;
    }
    if (!http_line.empty()) {
        return Truncate(http_line, 72);
    }
    return "could not reach Gemini Live";
}

std::string FetchGeminiErrorBody(const std::string& api_key) {
    if (api_key.empty()) {
        return {};
    }
    esp_http_client_config_t cfg = {};
    cfg.url = "https://generativelanguage.googleapis.com/v1beta/models?pageSize=1";
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 8000;
    cfg.method = HTTP_METHOD_GET;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        return {};
    }
    esp_http_client_set_header(client, "x-goog-api-key", api_key.c_str());
    std::string body;
    if (esp_http_client_open(client, 0) == ESP_OK) {
        esp_http_client_fetch_headers(client);
        int status = esp_http_client_get_status_code(client);
        char chunk[128];
        while (body.size() < 512) {
            int n = esp_http_client_read(client, chunk, sizeof(chunk));
            if (n <= 0) {
                break;
            }
            body.append(chunk, n);
        }
        ESP_LOGE(TAG, "Gemini HTTP diagnose status=%d body=%s", status, Truncate(body, 240).c_str());
        if (status != 200) {
            std::string msg = GoogleJsonMessage(body);
            char buf[120];
            snprintf(buf, sizeof(buf), "HTTP %d %s", status, msg.c_str());
            body = Truncate(buf, 96);
        } else {
            body.clear();
        }
        esp_http_client_close(client);
    } else {
        ESP_LOGE(TAG, "Gemini HTTP diagnose open failed");
    }
    esp_http_client_cleanup(client);
    return body;
}

std::string JsonEscapeFree(cJSON* root) {
    char* printed = cJSON_PrintUnformatted(root);
    std::string out = printed ? printed : "";
    if (printed) {
        cJSON_free(printed);
    }
    cJSON_Delete(root);
    return out;
}

float RmsLevel(const int16_t* samples, size_t count) {
    if (count == 0) {
        return 0.f;
    }
    double acc = 0;
    // Subsample so a large chunk stays cheap.
    size_t step = count > 256 ? count / 256 : 1;
    size_t n = 0;
    for (size_t i = 0; i < count; i += step) {
        double s = samples[i] / 32768.0;
        acc += s * s;
        n++;
    }
    float rms = n ? static_cast<float>(std::sqrt(acc / n)) : 0.f;
    // Speech sits well below full scale; lift it so the face can see it.
    float level = rms * 3.2f;
    if (level > 1.f) {
        level = 1.f;
    }
    return level;
}

}  // namespace

const char* StateName(State state) {
    switch (state) {
        case State::kIdle:
            return "idle";
        case State::kConnecting:
            return "connecting";
        case State::kListening:
            return "listening";
        case State::kThinking:
            return "thinking";
        case State::kSpeaking:
            return "speaking";
        case State::kError:
            return "error";
    }
    return "idle";
}

struct Client::Impl {
    Client* owner = nullptr;
    Config config;
    Callbacks callbacks;
    Persona persona;
    std::vector<Tool> tools;
    std::string session_context;
    std::mutex mu;
    std::mutex session_mu;

    esp_websocket_client_handle_t ws = nullptr;
    EventGroupHandle_t events = nullptr;
    QueueHandle_t tool_queue = nullptr;
    TaskHandle_t tool_task = nullptr;
    TaskHandle_t maint_task = nullptr;
    TaskHandle_t send_task = nullptr;
    std::mutex send_mu;
    std::mutex mic_mu;
    int connect_backoff_ms = 1000;
    int64_t next_connect_us = 0;
    std::string setup_error;
    std::string connect_error;
    std::string close_reason;
    std::string http_line;
    int close_code = 0;
    int http_status = 0;
    esp_websocket_event_data_t last_ws_error = {};
    bool have_ws_error = false;

    char* rx = nullptr;
    size_t rx_len = 0;
    bool rx_overflow = false;
    uint8_t* pcm = nullptr;

    std::atomic<int64_t> t_release_us{0};
    std::atomic<int64_t> t_activity_end_us{0};
    std::atomic<int64_t> t_first_msg_us{0};
    std::atomic<int64_t> t_first_audio_us{0};
    std::atomic<int64_t> t_playback_us{0};
    std::atomic<bool> await_reply{false};
    std::string latency_line;

    std::atomic<bool> setup_done{false};
    std::atomic<bool> closing{false};
    std::atomic<bool> talking{false};
    std::atomic<bool> mic_forward{true};
    std::atomic<bool> drop_audio{false};
    std::atomic<bool> reconnect_requested{false};
    std::atomic<bool> go_away{false};

    std::string resume_handle;
    size_t resume_persona_hash = 0;
    int64_t resume_handle_us = 0;
    size_t setup_persona_hash = 0;
    bool resuming = false;
    bool retry_fresh_ = false;

    std::vector<int16_t> uplink;
    int64_t last_activity_us = 0;
    std::string pending_context_send;

    void SetState(State state) {
        State prev = owner->state_.exchange(state);
        if (prev != state && callbacks.on_state) {
            callbacks.on_state(state);
        }
    }

    void Fail(const std::string& message) {
        owner->last_error_ = message;
        ESP_LOGE(TAG, "%s", message.c_str());
        SetState(State::kError);
        if (callbacks.on_error) {
            callbacks.on_error(message);
        }
    }

    bool SendRaw(const std::string& text) {
        std::lock_guard<std::mutex> lock(send_mu);
        if (ws == nullptr || !esp_websocket_client_is_connected(ws)) {
            return false;
        }
        // 400 ms is long enough for a congested link and short enough that a
        // stuck send cannot stall the caller for seconds.
        int sent = esp_websocket_client_send_text(ws, text.c_str(), text.size(), pdMS_TO_TICKS(1000));
        if (sent < 0) {
            ESP_LOGW(TAG, "websocket send failed");
            return false;
        }
        last_activity_us = esp_timer_get_time();
        return true;
    }

    size_t PersonaHash() const {
        std::string blob = persona.system_prompt + "|" + persona.voice_name + "|" +
                           config.model + "|" +
                           (config.input_mode == InputMode::kPushToTalk ? "ptt" : "open");
        return std::hash<std::string>{}(blob);
    }

    std::string BuildSetup() {
        cJSON* root = cJSON_CreateObject();
        cJSON* setup = cJSON_AddObjectToObject(root, "setup");
        std::string model = config.model;
        if (model.rfind("models/", 0) != 0) {
            model = "models/" + model;
        }
        cJSON_AddStringToObject(setup, "model", model.c_str());

        cJSON* gen = cJSON_AddObjectToObject(setup, "generationConfig");
        cJSON* modalities = cJSON_AddArrayToObject(gen, "responseModalities");
        cJSON_AddItemToArray(modalities, cJSON_CreateString("AUDIO"));
        // gemini-live-1 defaults to MINIMAL when this is omitted. Set it
        // explicitly so a stored model cannot sit in background reasoning and
        // speak a few words, pause, then continue.
        cJSON* thinking = cJSON_AddObjectToObject(gen, "thinkingConfig");
        cJSON_AddStringToObject(thinking, "thinkingLevel", "MINIMAL");
        cJSON* speech = cJSON_AddObjectToObject(gen, "speechConfig");
        cJSON* voice = cJSON_AddObjectToObject(cJSON_AddObjectToObject(speech, "voiceConfig"),
                                               "prebuiltVoiceConfig");
        const char* voice_name = persona.voice_name.empty() ? "Algenib" : persona.voice_name.c_str();
        cJSON_AddStringToObject(voice, "voiceName", voice_name);
        cJSON_AddStringToObject(speech, "languageCode", "en-US");

        std::string prompt = persona.system_prompt;
        if (!session_context.empty()) {
            prompt += "\n\n";
            prompt += session_context;
        }
        cJSON* sys = cJSON_AddObjectToObject(setup, "systemInstruction");
        cJSON* part = cJSON_CreateObject();
        cJSON_AddStringToObject(part, "text", prompt.c_str());
        cJSON_AddItemToArray(cJSON_AddArrayToObject(sys, "parts"), part);

        cJSON_AddObjectToObject(cJSON_AddObjectToObject(setup, "contextWindowCompression"),
                                "slidingWindow");

        cJSON* resumption = cJSON_AddObjectToObject(setup, "sessionResumption");
        setup_persona_hash = PersonaHash();
        int64_t now = esp_timer_get_time();
        resuming = false;
        if (!resume_handle.empty() && resume_persona_hash == setup_persona_hash &&
            now - resume_handle_us < kResumeMaxAgeUs) {
            cJSON_AddStringToObject(resumption, "handle", resume_handle.c_str());
            resuming = true;
        }

        cJSON* realtime = cJSON_AddObjectToObject(setup, "realtimeInputConfig");
        cJSON* vad = cJSON_AddObjectToObject(realtime, "automaticActivityDetection");
        if (config.input_mode == InputMode::kPushToTalk) {
            cJSON_AddBoolToObject(vad, "disabled", true);
        } else {
            cJSON_AddStringToObject(vad, "startOfSpeechSensitivity", "START_SENSITIVITY_LOW");
            cJSON_AddStringToObject(vad, "endOfSpeechSensitivity", "END_SENSITIVITY_LOW");
            cJSON_AddNumberToObject(vad, "prefixPaddingMs", 200);
            cJSON_AddNumberToObject(vad, "silenceDurationMs", 700);
        }

        cJSON* in_tx = cJSON_AddObjectToObject(setup, "inputAudioTranscription");
        cJSON* in_langs = cJSON_AddArrayToObject(in_tx, "languageCodes");
        cJSON_AddItemToArray(in_langs, cJSON_CreateString("en-US"));
        cJSON* out_tx = cJSON_AddObjectToObject(setup, "outputAudioTranscription");
        cJSON* out_langs = cJSON_AddArrayToObject(out_tx, "languageCodes");
        cJSON_AddItemToArray(out_langs, cJSON_CreateString("en-US"));

        cJSON* tools_arr = cJSON_AddArrayToObject(setup, "tools");
        cJSON* fn_tool = cJSON_CreateObject();
        cJSON* decls = cJSON_AddArrayToObject(fn_tool, "functionDeclarations");
        auto add_tool = [&](const Tool& tool) {
            if (tool.name.empty()) {
                return;
            }
            cJSON* d = cJSON_CreateObject();
            cJSON_AddStringToObject(d, "name", tool.name.c_str());
            cJSON_AddStringToObject(d, "description", tool.description.c_str());
            // NON_BLOCKING lets the model keep speaking while the board shows
            // the card or runs the note. BLOCKING inserted a pause after every
            // tool call.
            cJSON_AddStringToObject(d, "behavior", "NON_BLOCKING");
            if (!tool.parameters_json.empty()) {
                cJSON* params = cJSON_Parse(tool.parameters_json.c_str());
                if (params) {
                    cJSON_AddItemToObject(d, "parameters", params);
                }
            }
            cJSON_AddItemToArray(decls, d);
        };
        {
            std::lock_guard<std::mutex> lock(mu);
            for (const auto& tool : tools) {
                add_tool(tool);
            }
            for (const auto& tool : persona.tools) {
                add_tool(tool);
            }
        }
        cJSON_AddItemToArray(tools_arr, fn_tool);
        // Official Live tools docs for gemini-live-1 list Google Search as
        // supported and show it beside function declarations. Code execution
        // is not supported on the current Live models.
        cJSON* search_tool = cJSON_CreateObject();
        cJSON_AddObjectToObject(search_tool, "googleSearch");
        cJSON_AddItemToArray(tools_arr, search_tool);

        // Proactive audio is permanently on for gemini-live-1. Sending false
        // is rejected. Affective dialog is not supported on this model.
        std::string model_id = config.model;
        if (model_id.rfind("models/", 0) == 0) {
            model_id = model_id.substr(7);
        }
        if (model_id == "gemini-live-1" || model_id == "gemini-4-live" ||
            model_id == "gemini-3.8-live" || model_id == "gemini-2.5-flash-native-audio-preview" ||
            model_id.find("flash-live") != std::string::npos) {
            cJSON* proactivity = cJSON_AddObjectToObject(setup, "proactivity");
            cJSON_AddBoolToObject(proactivity, "proactiveAudio", true);
        }

        std::string out = JsonEscapeFree(root);
        ESP_LOGI(TAG, "setup %u bytes, model %s, resume %s", (unsigned)out.size(),
                 config.model.c_str(), resuming ? "yes" : "no");
        return out;
    }

    Tool* FindTool(const std::string& name) {
        for (auto& tool : tools) {
            if (tool.name == name) {
                return &tool;
            }
        }
        for (auto& tool : persona.tools) {
            if (tool.name == name) {
                return &tool;
            }
        }
        return nullptr;
    }

    void SendToolResponse(const std::string& id, const std::string& name, const std::string& result_json) {
        cJSON* root = cJSON_CreateObject();
        cJSON* tr = cJSON_AddObjectToObject(root, "toolResponse");
        cJSON* arr = cJSON_AddArrayToObject(tr, "functionResponses");
        cJSON* fr = cJSON_CreateObject();
        if (!id.empty()) {
            cJSON_AddStringToObject(fr, "id", id.c_str());
        }
        cJSON_AddStringToObject(fr, "name", name.c_str());
        cJSON* parsed = cJSON_Parse(result_json.c_str());
        cJSON_AddItemToObject(fr, "response", parsed ? parsed : cJSON_CreateObject());
        cJSON_AddItemToArray(arr, fr);
        SendRaw(JsonEscapeFree(root));
    }

    struct ToolJob {
        char* id;
        char* name;
        char* args;
    };

    void HandleToolCall(const cJSON* tool_call) {
        const cJSON* calls = cJSON_GetObjectItem(tool_call, "functionCalls");
        const cJSON* call = nullptr;
        cJSON_ArrayForEach(call, calls) {
            const cJSON* id = cJSON_GetObjectItem(call, "id");
            const cJSON* name = cJSON_GetObjectItem(call, "name");
            const cJSON* args = cJSON_GetObjectItem(call, "args");
            if (!cJSON_IsString(name)) {
                continue;
            }
            auto* job = new ToolJob{};
            job->id = strdup(cJSON_IsString(id) ? id->valuestring : "");
            job->name = strdup(name->valuestring);
            char* printed = args ? cJSON_PrintUnformatted(args) : nullptr;
            job->args = printed ? printed : strdup("{}");
            if (tool_queue == nullptr || xQueueSend(tool_queue, &job, 0) != pdTRUE) {
                ESP_LOGW(TAG, "tool queue full, rejecting %s", job->name);
                SendToolResponse(job->id, job->name, "{\"error\":\"busy\"}");
                free(job->id);
                free(job->name);
                free(job->args);
                delete job;
            } else {
                SetState(State::kThinking);
            }
        }
    }

    void NoteFirstServerMessage() {
        if (!await_reply.load() || t_first_msg_us.load() != 0) {
            return;
        }
        t_first_msg_us.store(esp_timer_get_time());
        RefreshLatencyLine();
        ESP_LOGI(TAG, "first server message, %s", latency_line.c_str());
    }

    void RefreshLatencyLine() {
        int64_t release = t_release_us.load();
        int64_t ended = t_activity_end_us.load();
        int64_t msg = t_first_msg_us.load();
        int64_t audio = t_first_audio_us.load();
        int64_t play = t_playback_us.load();
        auto ms = [](int64_t from, int64_t to) -> int {
            if (from == 0 || to == 0 || to < from) {
                return -1;
            }
            return static_cast<int>((to - from) / 1000);
        };
        char buf[96];
        snprintf(buf, sizeof(buf), "lat end=%d msg=%d aud=%d play=%d", ms(release, ended),
                 ms(ended, msg), ms(ended, audio), ms(ended, play));
        latency_line = buf;
    }

    void DeliverPcm(const int16_t* samples, size_t count) {
        if (samples == nullptr || count == 0 || drop_audio.load()) {
            return;
        }
        float level = RmsLevel(samples, count);
        float prev = owner->output_level_.load();
        owner->output_level_.store(prev * 0.55f + level * 0.45f);
        if (owner->state_.load() != State::kSpeaking) {
            SetState(State::kSpeaking);
        }
        last_activity_us = esp_timer_get_time();
        if (await_reply.load() && t_first_audio_us.load() == 0) {
            t_first_audio_us.store(last_activity_us);
            RefreshLatencyLine();
            ESP_LOGI(TAG, "first audio chunk, %s", latency_line.c_str());
        }
        if (callbacks.on_audio) {
            callbacks.on_audio(samples, count);
        }
    }

    void DeliverAudioB64(const char* b64, size_t b64_len) {
        if (drop_audio.load() || b64 == nullptr || b64_len == 0 || pcm == nullptr) {
            return;
        }
        size_t out_len = 0;
        int rc = mbedtls_base64_decode(pcm, kPcmCap, &out_len,
                                       reinterpret_cast<const unsigned char*>(b64), b64_len);
        if (rc != 0 || out_len < 2) {
            return;
        }
        DeliverPcm(reinterpret_cast<const int16_t*>(pcm), out_len / 2);
    }

    static void DeliverAudioThunk(const char* b64, size_t b64_len, void* ctx) {
        static_cast<Impl*>(ctx)->DeliverAudioB64(b64, b64_len);
    }

    void ApplyTurnFlags(bool interrupted, bool turn_complete, const std::string& interaction) {
        if (interrupted) {
            drop_audio.store(false);
            owner->output_level_.store(0);
            if (callbacks.on_interrupt_playback) {
                callbacks.on_interrupt_playback();
            }
            SetState(talking.load() ? State::kListening : State::kIdle);
            return;
        }
        if (!turn_complete) {
            return;
        }
        drop_audio.store(false);
        owner->output_level_.store(0);
        // gemini-live-1 sends turnComplete after each spoken segment. If
        // interactionStatus is still IN_PROGRESS, more audio is coming.
        bool still_working = interaction.find("IN_PROGRESS") != std::string::npos;
        if (still_working) {
            SetState(State::kThinking);
            return;
        }
        await_reply.store(false);
        if (talking.load()) {
            SetState(State::kListening);
        } else if (config.input_mode == InputMode::kOpenMic && mic_forward.load()) {
            SetState(State::kListening);
        } else {
            SetState(State::kIdle);
        }
    }

    void HandleServerContent(const cJSON* content) {
        const cJSON* input = cJSON_GetObjectItem(
            cJSON_GetObjectItem(content, "inputTranscription"), "text");
        if (cJSON_IsString(input) && input->valuestring[0] != '\0') {
            last_activity_us = esp_timer_get_time();
            if (callbacks.on_input_transcript) {
                callbacks.on_input_transcript(input->valuestring);
            }
            if (owner->state_.load() != State::kSpeaking) {
                SetState(State::kThinking);
            }
        }

        const cJSON* parts =
            cJSON_GetObjectItem(cJSON_GetObjectItem(content, "modelTurn"), "parts");
        const cJSON* part = nullptr;
        cJSON_ArrayForEach(part, parts) {
            const cJSON* data =
                cJSON_GetObjectItem(cJSON_GetObjectItem(part, "inlineData"), "data");
            if (cJSON_IsString(data)) {
                DeliverAudioB64(data->valuestring, strlen(data->valuestring));
            }
        }

        const cJSON* output = cJSON_GetObjectItem(
            cJSON_GetObjectItem(content, "outputTranscription"), "text");
        if (cJSON_IsString(output) && output->valuestring[0] != '\0') {
            if (callbacks.on_output_transcript) {
                callbacks.on_output_transcript(output->valuestring);
            }
        }

        const cJSON* status = cJSON_GetObjectItem(content, "interactionStatus");
        std::string interaction = cJSON_IsString(status) ? status->valuestring : "";
        ApplyTurnFlags(cJSON_IsTrue(cJSON_GetObjectItem(content, "interrupted")),
                       cJSON_IsTrue(cJSON_GetObjectItem(content, "turnComplete")), interaction);
    }

    void HandleAudioMessageFast(const char* data, size_t len) {
        std::string text;
        if (ExtractTranscript(data, len, "inputTranscription", &text)) {
            last_activity_us = esp_timer_get_time();
            if (callbacks.on_input_transcript) {
                callbacks.on_input_transcript(text);
            }
            if (owner->state_.load() != State::kSpeaking) {
                SetState(State::kThinking);
            }
        }
        ForEachInlineAudio(data, len, &Impl::DeliverAudioThunk, this);
        if (ExtractTranscript(data, len, "outputTranscription", &text)) {
            if (callbacks.on_output_transcript) {
                callbacks.on_output_transcript(text);
            }
        }
        std::string interaction;
        JsonKeyString(data, len, "interactionStatus", &interaction);
        ApplyTurnFlags(JsonKeyTrue(data, len, "interrupted"), JsonKeyTrue(data, len, "turnComplete"),
                       interaction);
    }

    void HandleMessage(const char* data, size_t len) {
        NoteFirstServerMessage();
        const bool has_audio =
            memmem(data, len, "\"inlineData\"", 12) != nullptr;
        const bool needs_tree = memmem(data, len, "\"toolCall\"", 10) != nullptr ||
                                memmem(data, len, "\"setupComplete\"", 15) != nullptr ||
                                memmem(data, len, "\"sessionResumptionUpdate\"", 25) != nullptr ||
                                memmem(data, len, "\"goAway\"", 8) != nullptr ||
                                memmem(data, len, "\"error\"", 7) != nullptr;
        if (has_audio && !needs_tree) {
            HandleAudioMessageFast(data, len);
            return;
        }
        cJSON* root = cJSON_ParseWithLength(data, len);
        if (root == nullptr) {
            ESP_LOGW(TAG, "bad JSON (%u bytes)", (unsigned)len);
            return;
        }
        if (cJSON_GetObjectItem(root, "setupComplete")) {
            setup_done.store(true);
            owner->session_open_.store(true);
            xEventGroupSetBits(events, kSetupDoneBit);
            ESP_LOGI(TAG, "setup complete");
        }
        if (const cJSON* content = cJSON_GetObjectItem(root, "serverContent")) {
            HandleServerContent(content);
        }
        if (const cJSON* tool_call = cJSON_GetObjectItem(root, "toolCall")) {
            HandleToolCall(tool_call);
        }
        if (const cJSON* update = cJSON_GetObjectItem(root, "sessionResumptionUpdate")) {
            // Current reference names the handle newHandle. Older notes also
            // mention token. Accept either so a rename cannot strand resume.
            const cJSON* handle = cJSON_GetObjectItem(update, "newHandle");
            if (!cJSON_IsString(handle)) {
                handle = cJSON_GetObjectItem(update, "token");
            }
            if (cJSON_IsTrue(cJSON_GetObjectItem(update, "resumable")) && cJSON_IsString(handle) &&
                handle->valuestring[0] != '\0') {
                resume_handle = handle->valuestring;
                resume_handle_us = esp_timer_get_time();
                resume_persona_hash = setup_persona_hash;
            }
        }
        if (cJSON_GetObjectItem(root, "goAway")) {
            ESP_LOGW(TAG, "server goAway");
            go_away.store(true);
        }
        if (const cJSON* err = cJSON_GetObjectItem(root, "error")) {
            const cJSON* message = cJSON_GetObjectItem(err, "message");
            if (cJSON_IsString(message) && message->valuestring[0] != '\0') {
                setup_error = message->valuestring;
                if (setup_error.size() > 96) {
                    setup_error.resize(96);
                }
            } else {
                setup_error = "Gemini rejected the session";
            }
            ESP_LOGE(TAG, "server error: %s", setup_error.c_str());
            if (!setup_done.load()) {
                xEventGroupSetBits(events, kSetupFailBit);
            }
        }
        cJSON_Delete(root);
    }

    void OnWsEvent(esp_websocket_event_id_t event, esp_websocket_event_data_t* data) {
        if (event == WEBSOCKET_EVENT_DATA && data) {
            if (rx == nullptr || data->op_code == 0x08) {
                return;
            }
            if (data->payload_offset == 0 && data->op_code != 0x00) {
                rx_len = 0;
                rx_overflow = false;
            }
            if (rx_overflow) {
                return;
            }
            if (rx_len + data->data_len > kRxCap) {
                ESP_LOGW(TAG, "rx overflow, dropping message");
                rx_overflow = true;
                rx_len = 0;
                return;
            }
            if (data->data_len > 0 && data->data_ptr) {
                memcpy(rx + rx_len, data->data_ptr, data->data_len);
                rx_len += data->data_len;
            }
            bool finished = data->fin && (data->payload_offset + data->data_len >= data->payload_len);
            if (finished && rx_len > 0) {
                rx[rx_len] = '\0';
                HandleMessage(rx, rx_len);
                rx_len = 0;
            }
        } else if (event == WEBSOCKET_EVENT_HEADER_RECEIVED && data && data->data_ptr) {
            std::string line(data->data_ptr, data->data_len);
            ESP_LOGI(TAG, "ws header: %s", Truncate(line, 120).c_str());
            if (line.rfind("HTTP/", 0) == 0) {
                http_line = line;
                int code = 0;
                if (sscanf(line.c_str(), "HTTP/%*s %d", &code) == 1) {
                    http_status = code;
                }
            }
        } else if (event == WEBSOCKET_EVENT_CLOSED && data) {
            close_code = data->close_status_code;
            close_reason.clear();
            if (data->data_ptr && data->data_len > 2) {
                close_reason.assign(data->data_ptr + 2, data->data_len - 2);
            }
            ESP_LOGW(TAG, "ws closed code=%d reason=%s", close_code, close_reason.c_str());
        } else if (event == WEBSOCKET_EVENT_DISCONNECTED || event == WEBSOCKET_EVENT_ERROR) {
            bool was_open = owner->session_open_.load();
            setup_done.store(false);
            owner->session_open_.store(false);
            if (data) {
                if (event == WEBSOCKET_EVENT_ERROR) {
                    last_ws_error = *data;
                    have_ws_error = true;
                }
                if (data->close_status_code != 0) {
                    close_code = data->close_status_code;
                }
                if (data->error_handle.esp_ws_handshake_status_code > 0) {
                    http_status = data->error_handle.esp_ws_handshake_status_code;
                }
            }
            connect_error = DescribeWsFailure(have_ws_error ? &last_ws_error : data, close_code,
                                              close_reason, http_status, http_line);
            ESP_LOGE(TAG, "ws %s: %s", event == WEBSOCKET_EVENT_ERROR ? "error" : "disconnect",
                     connect_error.c_str());
            xEventGroupSetBits(events, kSetupFailBit);
            // A close during connect is reported by OpenSocket with a specific
            // hint. Only an established session gets the link-lost face.
            if (!closing.load() && was_open && owner->state_.load() != State::kError) {
                ESP_LOGW(TAG, "socket closed code=%d reason=%s", close_code, close_reason.c_str());
                owner->last_error_ = connect_error.empty() ? "Gemini link lost. Tap to retry"
                                                           : connect_error;
                SetState(State::kError);
                if (callbacks.on_error) {
                    callbacks.on_error(owner->last_error_);
                }
            }
        }
    }

    static void WsHandler(void* arg, esp_event_base_t, int32_t event_id, void* event_data) {
        auto* self = static_cast<Impl*>(arg);
        self->OnWsEvent(static_cast<esp_websocket_event_id_t>(event_id),
                        static_cast<esp_websocket_event_data_t*>(event_data));
    }

    void DestroySocket() {
        std::lock_guard<std::mutex> session_lock(session_mu);
        DestroySocketLocked();
    }

    void DestroySocketLocked() {
        std::lock_guard<std::mutex> lock(send_mu);
        if (ws) {
            esp_websocket_client_stop(ws);
            esp_websocket_client_destroy(ws);
            ws = nullptr;
        }
    }

    bool OpenSocket() {
        for (int attempt = 0; attempt < 2; ++attempt) {
            retry_fresh_ = false;
            if (OpenSocketOnce()) {
                return true;
            }
            if (!retry_fresh_) {
                return false;
            }
        }
        Fail("Gemini rejected the session (key, model, or quota)");
        return false;
    }

    bool OpenSocketOnce() {
        std::lock_guard<std::mutex> session_lock(session_mu);
        if (owner->session_open_.load() && setup_done.load()) {
            return true;
        }
        int64_t now_us = esp_timer_get_time();
        if (now_us < next_connect_us) {
            Fail("Gemini busy. Wait, then tap");
            return false;
        }
        DestroySocketLocked();
        closing.store(false);
        setup_done.store(false);
        drop_audio.store(false);
        talking.store(false);
        {
            std::lock_guard<std::mutex> lock(mic_mu);
            uplink.clear();
        }
        rx_len = 0;
        setup_error.clear();
        connect_error.clear();
        close_reason.clear();
        http_line.clear();
        close_code = 0;
        http_status = 0;
        have_ws_error = false;
        last_ws_error = {};
        xEventGroupClearBits(events, kSetupDoneBit | kSetupFailBit);
        SetState(State::kConnecting);

        if (config.api_key.empty()) {
            Fail("Gemini API key is missing");
            return false;
        }
        if (rx == nullptr) {
            Fail("No memory for Gemini receive buffer");
            return false;
        }
        if (!WaitForClock(15000)) {
            Fail(std::string("SNTP timeout, ") + ClockLine());
            return false;
        }

        // AQ. authorization keys are rejected in ?key=. Send the key in the
        // x-goog-api-key header. Any key format is accepted. The header is
        // never logged. Classic AIza keys also work with this header.
        std::string uri = kEndpoint;
        std::string auth_header = "x-goog-api-key: " + config.api_key + "\r\n";

        esp_websocket_client_config_t ws_cfg = {};
        ws_cfg.uri = uri.c_str();
        ws_cfg.headers = auth_header.c_str();
        ws_cfg.buffer_size = kWsBufferBytes;
        ws_cfg.task_stack = 12288;
        ws_cfg.task_prio = 7;
        ws_cfg.task_core_id_set = true;
        ws_cfg.task_core_id = 0;
        ws_cfg.network_timeout_ms = 10000;
        ws_cfg.reconnect_timeout_ms = 10000;
        ws_cfg.disable_auto_reconnect = true;
        ws_cfg.crt_bundle_attach = esp_crt_bundle_attach;
        ws_cfg.keep_alive_enable = true;
        ws_cfg.keep_alive_idle = 20;
        ws_cfg.keep_alive_interval = 10;
        ws_cfg.keep_alive_count = 3;

        ws = esp_websocket_client_init(&ws_cfg);
        // Wipe the local copy; the client keeps its own.
        auth_header.assign(auth_header.size(), '\0');
        if (ws == nullptr) {
            Fail("websocket init failed");
            return false;
        }
        esp_websocket_register_events(ws, WEBSOCKET_EVENT_ANY, &Impl::WsHandler, this);
        ESP_LOGI(TAG, "connecting to Gemini Live %s", kEndpoint);
        if (esp_websocket_client_start(ws) != ESP_OK) {
            DestroySocketLocked();
            Fail("websocket start failed");
            return false;
        }

        // Wait until the socket is up, then send setup. The client has no
        // separate connected wait helper that is stable across IDF versions,
        // so poll briefly.
        bool connected = false;
        for (int i = 0; i < 100; ++i) {
            if (esp_websocket_client_is_connected(ws)) {
                connected = true;
                break;
            }
            EventBits_t bits = xEventGroupGetBits(events);
            if (bits & kSetupFailBit) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (!connected) {
            DestroySocketLocked();
            if (resuming) {
                ESP_LOGW(TAG, "resume connect failed; retrying fresh");
                resume_handle.clear();
                // Drop the lock across the retry by returning a sentinel via recursion
                // after unlocking. Handled below by the caller loop.
                retry_fresh_ = true;
                return false;
            }
            NoteConnectFailure();
            std::string detail = connect_error;
            if (detail.empty() || detail == "could not reach Gemini Live") {
                std::string http = FetchGeminiErrorBody(config.api_key);
                if (!http.empty()) {
                    detail = http;
                }
            } else if (http_status >= 400) {
                std::string http = FetchGeminiErrorBody(config.api_key);
                if (!http.empty()) {
                    detail = http;
                }
            }
            if (detail.empty() || detail == "could not reach Gemini Live" ||
                detail.find("TLS cert failed") != std::string::npos) {
                std::string link = ProbeGeminiLink();
                if (!link.empty()) {
                    detail = link;
                }
            }
            if (detail.empty()) {
                detail = "could not reach Gemini Live";
            }
            Fail(detail);
            return false;
        }

        if (!SendRaw(BuildSetup())) {
            DestroySocketLocked();
            Fail("setup send failed");
            return false;
        }

        EventBits_t bits = xEventGroupWaitBits(events, kSetupDoneBit | kSetupFailBit, pdTRUE,
                                               pdFALSE, pdMS_TO_TICKS(kSetupTimeoutMs));
        if (!(bits & kSetupDoneBit)) {
            DestroySocketLocked();
            if (resuming) {
                ESP_LOGW(TAG, "resume handle rejected; starting a fresh session");
                resume_handle.clear();
                retry_fresh_ = true;
                return false;
            }
            if (!retry_fresh_) {
                NoteConnectFailure();
                Fail(setup_error.empty() ? "Gemini rejected the session (key, model, or quota)"
                                         : setup_error);
            }
            return false;
        }

        connect_backoff_ms = 1000;
        next_connect_us = 0;
        last_activity_us = esp_timer_get_time();
        if (config.input_mode == InputMode::kOpenMic && mic_forward.load()) {
            SetState(State::kListening);
        } else {
            SetState(State::kIdle);
        }

        // Ledger text is already in the system instruction. Do not also send it
        // as realtimeInput text: that is a user turn and the model will speak.
        pending_context_send.clear();
        return true;
    }

    void NoteConnectFailure() {
        next_connect_us = esp_timer_get_time() + static_cast<int64_t>(connect_backoff_ms) * 1000;
        if (connect_backoff_ms < 8000) {
            connect_backoff_ms *= 2;
        }
    }

    void FlushUplink() {
        std::vector<int16_t> chunk;
        {
            std::lock_guard<std::mutex> lock(mic_mu);
            if (uplink.empty()) {
                return;
            }
            chunk.swap(uplink);
        }
        std::string b64 = Base64Encode(reinterpret_cast<const uint8_t*>(chunk.data()),
                                       chunk.size() * sizeof(int16_t));
        if (b64.empty()) {
            return;
        }
        std::string msg;
        msg.reserve(b64.size() + 80);
        msg += "{\"realtimeInput\":{\"audio\":{\"mimeType\":\"audio/pcm;rate=16000\",\"data\":\"";
        msg += b64;
        msg += "\"}}}";
        SendRaw(msg);
    }

    static void SendTask(void* arg) {
        auto* self = static_cast<Impl*>(arg);
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(20));
            if (!self->owner->session_open_.load() || !self->setup_done.load()) {
                continue;
            }
            bool ready = false;
            {
                std::lock_guard<std::mutex> lock(self->mic_mu);
                ready = self->uplink.size() >= kUplinkBatchSamples;
            }
            if (ready) {
                self->FlushUplink();
            }
        }
    }

    static void ToolTask(void* arg) {
        auto* self = static_cast<Impl*>(arg);
        ToolJob* job = nullptr;
        while (true) {
            if (xQueueReceive(self->tool_queue, &job, portMAX_DELAY) != pdTRUE || job == nullptr) {
                continue;
            }
            std::string result = "{\"error\":\"unknown tool\"}";
            std::function<std::string(const std::string&)> handler;
            {
                std::lock_guard<std::mutex> lock(self->mu);
                Tool* tool = self->FindTool(job->name);
                if (tool && tool->handler) {
                    handler = tool->handler;
                }
            }
            if (handler) {
                result = handler(job->args ? job->args : "{}");
                if (result.empty() || (result.front() != '{' && result.front() != '[')) {
                    result = "{\"result\":\"ok\"}";
                }
            }
            self->SendToolResponse(job->id ? job->id : "", job->name ? job->name : "", result);
            free(job->id);
            free(job->name);
            free(job->args);
            delete job;
        }
    }

    static void MaintTask(void* arg) {
        auto* self = static_cast<Impl*>(arg);
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(500));
            if (self->reconnect_requested.exchange(false)) {
                if (self->callbacks.on_reconnect_begin) {
                    self->callbacks.on_reconnect_begin();
                }
                self->closing.store(true);
                self->DestroySocket();
                self->owner->session_open_.store(false);
                self->resume_handle.clear();
                vTaskDelay(pdMS_TO_TICKS(200));
                self->OpenSocket();
                if (self->callbacks.on_reconnect_end) {
                    self->callbacks.on_reconnect_end();
                }
                continue;
            }
            if (self->go_away.exchange(false) && self->owner->session_open_.load()) {
                ESP_LOGI(TAG, "reconnecting after goAway");
                self->closing.store(true);
                self->DestroySocket();
                self->owner->session_open_.store(false);
                self->OpenSocket();
                continue;
            }
            if (!self->owner->session_open_.load()) {
                continue;
            }
            if (self->talking.load() || self->owner->state_.load() == State::kSpeaking ||
                self->owner->state_.load() == State::kThinking) {
                continue;
            }
            int64_t idle = esp_timer_get_time() - self->last_activity_us;
            if (idle > kIdleCloseUs) {
                ESP_LOGI(TAG, "idle close");
                self->closing.store(true);
                self->DestroySocket();
                self->owner->session_open_.store(false);
                self->SetState(State::kIdle);
            }
        }
    }
};

Client::Client() {
    impl_ = new Impl();
    impl_->owner = this;
    impl_->events = xEventGroupCreate();
    impl_->rx = static_cast<char*>(heap_caps_malloc(kRxCap + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (impl_->rx == nullptr) {
        impl_->rx = static_cast<char*>(malloc(kRxCap + 1));
    }
    impl_->pcm = static_cast<uint8_t*>(heap_caps_malloc(kPcmCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (impl_->pcm == nullptr) {
        impl_->pcm = static_cast<uint8_t*>(malloc(kPcmCap));
    }
    impl_->tool_queue = xQueueCreate(8, sizeof(Impl::ToolJob*));
    xTaskCreate(&Impl::ToolTask, "gl_tool", 8192, impl_, 5, &impl_->tool_task);
    xTaskCreate(&Impl::MaintTask, "gl_maint", 12288, impl_, 4, &impl_->maint_task);
    xTaskCreate(&Impl::SendTask, "gl_send", 8192, impl_, 5, &impl_->send_task);
}

Client::~Client() {
    CloseSession();
    // Tasks are process-lifetime for this firmware; the client is a singleton.
}

void Client::SetConfig(const Config& config) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->config = config;
}

void Client::SetCallbacks(Callbacks callbacks) {
    impl_->callbacks = std::move(callbacks);
}

void Client::RegisterTool(Tool tool) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    for (auto& existing : impl_->tools) {
        if (existing.name == tool.name) {
            existing = std::move(tool);
            return;
        }
    }
    impl_->tools.push_back(std::move(tool));
}

void Client::ClearTools() {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->tools.clear();
}

void Client::SetPersona(const Persona& persona) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        changed = impl_->persona.system_prompt != persona.system_prompt ||
                  impl_->persona.voice_name != persona.voice_name;
        impl_->persona = persona;
    }
    if (changed && session_open_.load()) {
        impl_->reconnect_requested.store(true);
    }
}

void Client::SetSessionContext(const std::string& text) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->session_context = text;
    impl_->pending_context_send = text;
}

void Client::SetInputMode(InputMode mode) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        changed = impl_->config.input_mode != mode;
        impl_->config.input_mode = mode;
    }
    if (changed && session_open_.load()) {
        impl_->resume_handle.clear();
        impl_->reconnect_requested.store(true);
    }
}

bool Client::EnsureSession(const std::string& extra_context) {
    if (!extra_context.empty()) {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->session_context.find(extra_context) == std::string::npos) {
            impl_->session_context += "\n";
            impl_->session_context += extra_context;
        }
        impl_->pending_context_send = impl_->session_context;
    }
    if (session_open_.load() && impl_->setup_done.load()) {
        return true;
    }
    return impl_->OpenSocket();
}

void Client::CloseSession() {
    impl_->closing.store(true);
    impl_->talking.store(false);
    impl_->DestroySocket();
    session_open_.store(false);
    impl_->setup_done.store(false);
    impl_->SetState(State::kIdle);
}

void Client::BeginTalk() {
    if (state_.load() == State::kSpeaking || state_.load() == State::kThinking) {
        impl_->drop_audio.store(true);
        output_level_.store(0);
        if (impl_->callbacks.on_interrupt_playback) {
            impl_->callbacks.on_interrupt_playback();
        }
    }
    if (!EnsureSession()) {
        return;
    }
    impl_->drop_audio.store(false);
    if (impl_->config.input_mode == InputMode::kPushToTalk) {
        impl_->SendRaw("{\"realtimeInput\":{\"activityStart\":{}}}");
    }
    impl_->talking.store(true);
    impl_->SetState(State::kListening);
}

void Client::EndTalk() {
    if (!impl_->talking.load()) {
        return;
    }
    impl_->t_release_us.store(esp_timer_get_time());
    impl_->t_activity_end_us.store(0);
    impl_->t_first_msg_us.store(0);
    impl_->t_first_audio_us.store(0);
    impl_->t_playback_us.store(0);
    impl_->FlushUplink();
    impl_->talking.store(false);
    if (impl_->config.input_mode == InputMode::kPushToTalk) {
        impl_->SendRaw("{\"realtimeInput\":{\"activityEnd\":{}}}");
    } else {
        impl_->SendRaw("{\"realtimeInput\":{\"audioStreamEnd\":true}}");
    }
    impl_->t_activity_end_us.store(esp_timer_get_time());
    impl_->await_reply.store(true);
    impl_->RefreshLatencyLine();
    ESP_LOGI(TAG, "PTT release, activity end sent, %s", impl_->latency_line.c_str());
    impl_->SetState(State::kThinking);
}

void Client::PushMic(const int16_t* samples, size_t count) {
    if (samples == nullptr || count == 0 || !session_open_.load() || !impl_->setup_done.load()) {
        return;
    }
    bool forward = false;
    if (impl_->config.input_mode == InputMode::kPushToTalk) {
        forward = impl_->talking.load();
    } else {
        forward = impl_->mic_forward.load();
    }
    if (!forward) {
        return;
    }
    // Queue only. The send task owns TLS so the audio task never blocks on Wi-Fi.
    std::lock_guard<std::mutex> lock(impl_->mic_mu);
    constexpr size_t kMaxQueued = 16000 * 400 / 1000;
    if (impl_->uplink.size() + count > kMaxQueued) {
        size_t drop = impl_->uplink.size() + count - kMaxQueued;
        if (drop >= impl_->uplink.size()) {
            impl_->uplink.clear();
        } else {
            impl_->uplink.erase(impl_->uplink.begin(), impl_->uplink.begin() + drop);
        }
    }
    impl_->uplink.insert(impl_->uplink.end(), samples, samples + count);
}

bool Client::NotePlaybackStarted() {
    if (impl_->t_playback_us.load() != 0) {
        return false;
    }
    impl_->t_playback_us.store(esp_timer_get_time());
    impl_->RefreshLatencyLine();
    ESP_LOGI(TAG, "playback start, %s", impl_->latency_line.c_str());
    return true;
}

std::string Client::LatencyLine() const {
    return impl_->latency_line;
}

void Client::SetMicForwarding(bool enabled) {
    impl_->mic_forward.store(enabled);
}

void Client::InjectText(const std::string& text) {
    if (text.empty()) {
        return;
    }
    if (!EnsureSession()) {
        return;
    }
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(cJSON_AddObjectToObject(root, "realtimeInput"), "text", text.c_str());
    impl_->SendRaw(JsonEscapeFree(root));
    impl_->SetState(State::kThinking);
}

namespace {

struct ProbeState {
    EventGroupHandle_t events = nullptr;
    std::string rx;
    std::string error;
    std::string close_reason;
    std::string http_line;
    int close_code = 0;
    int http_status = 0;
    bool setup_ok = false;
    bool have_ws_error = false;
    esp_websocket_event_data_t last_ws_error = {};
};

constexpr EventBits_t kProbeDone = BIT0;
constexpr EventBits_t kProbeFail = BIT1;

void ProbeHandler(void* arg, esp_event_base_t, int32_t event_id, void* event_data) {
    auto* st = static_cast<ProbeState*>(arg);
    auto event = static_cast<esp_websocket_event_id_t>(event_id);
    auto* data = static_cast<esp_websocket_event_data_t*>(event_data);
    if (event == WEBSOCKET_EVENT_DATA && data && data->data_ptr && data->op_code != 0x08) {
        if (data->payload_offset == 0 && data->op_code != 0x00) {
            st->rx.clear();
        }
        st->rx.append(data->data_ptr, data->data_len);
        bool finished = data->fin && (data->payload_offset + data->data_len >= data->payload_len);
        if (finished) {
            cJSON* root = cJSON_Parse(st->rx.c_str());
            if (root) {
                if (cJSON_GetObjectItem(root, "setupComplete")) {
                    st->setup_ok = true;
                    xEventGroupSetBits(st->events, kProbeDone);
                }
                if (const cJSON* err = cJSON_GetObjectItem(root, "error")) {
                    const cJSON* message = cJSON_GetObjectItem(err, "message");
                    st->error = cJSON_IsString(message) ? message->valuestring : "Gemini rejected the session";
                    xEventGroupSetBits(st->events, kProbeFail);
                }
                cJSON_Delete(root);
            }
            st->rx.clear();
        }
    } else if (event == WEBSOCKET_EVENT_HEADER_RECEIVED && data && data->data_ptr) {
        std::string line(data->data_ptr, data->data_len);
        ESP_LOGI(TAG, "probe header: %s", Truncate(line, 120).c_str());
        if (line.rfind("HTTP/", 0) == 0) {
            st->http_line = line;
            int code = 0;
            if (sscanf(line.c_str(), "HTTP/%*s %d", &code) == 1) {
                st->http_status = code;
            }
        }
    } else if (event == WEBSOCKET_EVENT_CLOSED && data) {
        st->close_code = data->close_status_code;
        if (data->data_ptr && data->data_len > 2) {
            st->close_reason.assign(data->data_ptr + 2, data->data_len - 2);
        }
        ESP_LOGW(TAG, "probe closed code=%d reason=%s", st->close_code, st->close_reason.c_str());
    } else if (event == WEBSOCKET_EVENT_ERROR || event == WEBSOCKET_EVENT_DISCONNECTED) {
        if (data && event == WEBSOCKET_EVENT_ERROR) {
            st->last_ws_error = *data;
            st->have_ws_error = true;
            if (data->error_handle.esp_ws_handshake_status_code > 0) {
                st->http_status = data->error_handle.esp_ws_handshake_status_code;
            }
            if (data->close_status_code != 0) {
                st->close_code = data->close_status_code;
            }
        }
        if (!st->setup_ok) {
            st->error = DescribeWsFailure(st->have_ws_error ? &st->last_ws_error : data, st->close_code,
                                          st->close_reason, st->http_status, st->http_line);
            xEventGroupSetBits(st->events, kProbeFail);
        }
    }
}

}  // namespace

std::string ProbeLiveSocket(const std::string& api_key, const std::string& model) {
    if (api_key.empty()) {
        return "No Gemini key is saved.";
    }
    if (!WaitForClock(15000)) {
        return std::string("SNTP timeout, ") + ClockLine();
    }
    std::string link = ProbeGeminiLink();
    if (!link.empty()) {
        return link;
    }
    ProbeState st;
    st.events = xEventGroupCreate();
    if (st.events == nullptr) {
        return "Could not start the Live socket check.";
    }
    std::string auth_header = "x-goog-api-key: " + api_key + "\r\n";
    esp_websocket_client_config_t ws_cfg = {};
    ws_cfg.uri = kEndpoint;
    ws_cfg.headers = auth_header.c_str();
    ws_cfg.buffer_size = 4096;
    ws_cfg.task_stack = 8192;
    ws_cfg.network_timeout_ms = 10000;
    ws_cfg.disable_auto_reconnect = true;
    ws_cfg.crt_bundle_attach = esp_crt_bundle_attach;
    esp_websocket_client_handle_t ws = esp_websocket_client_init(&ws_cfg);
    auth_header.assign(auth_header.size(), '\0');
    if (ws == nullptr) {
        vEventGroupDelete(st.events);
        return "websocket init failed";
    }
    esp_websocket_register_events(ws, WEBSOCKET_EVENT_ANY, &ProbeHandler, &st);
    ESP_LOGI(TAG, "probe Live socket %s", kEndpoint);
    if (esp_websocket_client_start(ws) != ESP_OK) {
        esp_websocket_client_destroy(ws);
        vEventGroupDelete(st.events);
        return "websocket start failed";
    }
    bool connected = false;
    for (int i = 0; i < 80; ++i) {
        if (esp_websocket_client_is_connected(ws)) {
            connected = true;
            break;
        }
        if (xEventGroupGetBits(st.events) & kProbeFail) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (!connected) {
        std::string detail = st.error;
        esp_websocket_client_stop(ws);
        esp_websocket_client_destroy(ws);
        vEventGroupDelete(st.events);
        if (detail.empty() || st.http_status >= 400) {
            std::string http = FetchGeminiErrorBody(api_key);
            if (!http.empty()) {
                detail = http;
            }
        }
        return detail.empty() ? "Live socket failed" : detail;
    }

    std::string model_id = model.empty() ? "gemini-live-1" : model;
    if (model_id.rfind("models/", 0) != 0) {
        model_id = "models/" + model_id;
    }
    std::string setup = std::string("{\"setup\":{\"model\":\"") + model_id +
                        "\",\"generationConfig\":{\"responseModalities\":[\"AUDIO\"]}}}";
    ESP_LOGI(TAG, "probe setup model %s", model_id.c_str());
    if (esp_websocket_client_send_text(ws, setup.c_str(), setup.size(), pdMS_TO_TICKS(4000)) < 0) {
        esp_websocket_client_stop(ws);
        esp_websocket_client_destroy(ws);
        vEventGroupDelete(st.events);
        return "Live socket setup send failed";
    }
    EventBits_t bits = xEventGroupWaitBits(st.events, kProbeDone | kProbeFail, pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(10000));
    std::string result;
    if (bits & kProbeDone) {
        result.clear();
    } else if (!st.error.empty()) {
        result = st.error;
    } else if (st.close_code != 0) {
        result = DescribeWsFailure(nullptr, st.close_code, st.close_reason, st.http_status, st.http_line);
    } else {
        result = "Live socket timed out";
    }
    esp_websocket_client_stop(ws);
    esp_websocket_client_destroy(ws);
    vEventGroupDelete(st.events);
    if (!result.empty()) {
        std::string again = ProbeGeminiLink();
        if (!again.empty()) {
            result = again;
        }
    }
    return result;
}

std::string ProbeGeminiLink() {
    ESP_LOGI(TAG, "link probe %s", ClockLine().c_str());
    if (!ClockReady()) {
        std::string err = std::string("SNTP timeout, ") + ClockLine();
        ESP_LOGE(TAG, "%s", err.c_str());
        return err;
    }
    std::string ip;
    std::string err;
    if (!ResolveGemini(&ip, &err)) {
        return err;
    }
    if (!TcpGemini(ip, &err)) {
        return err;
    }
    return TlsGemini();
}

std::string ClockStatusLine() { return ClockLine(); }

}  // namespace gemini_live
