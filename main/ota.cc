#include "ota.h"

#include "wifi_portal.h"

#include <esp_crt_bundle.h>
#include <esp_https_ota.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_system.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <mutex>
#include <string>

#define TAG "ota"

namespace {

std::mutex g_mu;
std::string g_url;
std::string g_status = "OTA IDLE";
bool g_request = false;
bool g_busy = false;

void SetStatus(const std::string& status) {
    std::lock_guard<std::mutex> lock(g_mu);
    g_status = status;
}

void RunUpdate(const std::string& url) {
    if (url.rfind("https://", 0) != 0) {
        SetStatus("NEED HTTPS");
        return;
    }
    if (!WifiIsConnected()) {
        SetStatus("OFFLINE");
        return;
    }
    SetStatus("UPDATING");
    esp_http_client_config_t http = {};
    http.url = url.c_str();
    http.crt_bundle_attach = esp_crt_bundle_attach;
    http.timeout_ms = 20000;
    http.keep_alive_enable = true;
    esp_https_ota_config_t cfg = {};
    cfg.http_config = &http;
    esp_err_t err = esp_https_ota(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "update failed: %s", esp_err_to_name(err));
        SetStatus("OTA FAILED");
        return;
    }
    SetStatus("REBOOT");
    esp_restart();
}

void OtaTask(void*) {
    while (true) {
        std::string url;
        bool go = false;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (g_request && !g_busy) {
                g_request = false;
                g_busy = true;
                go = true;
                url = g_url;
            }
        }
        if (go) {
            RunUpdate(url);
            std::lock_guard<std::mutex> lock(g_mu);
            g_busy = false;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

}  // namespace

void OtaInit() {
    xTaskCreate(OtaTask, "ota", 8192, nullptr, 3, nullptr);
}

void OtaSetUrl(const std::string& url) {
    std::lock_guard<std::mutex> lock(g_mu);
    g_url = url;
}

void OtaRequest() {
    std::lock_guard<std::mutex> lock(g_mu);
    g_request = true;
}

bool OtaBusy() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_busy;
}

std::string OtaStatus() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_status;
}

void OtaMarkValid() {
    const esp_partition_t* running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "ota image marked valid");
    }
}
