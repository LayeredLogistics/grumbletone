#include "wake_word.h"

#include <esp_log.h>
#include <sdkconfig.h>

#include <cstring>
#include <vector>

#define TAG "wake"

#if CONFIG_GRUMBLE_WAKE_WORD

#include "esp_wn_iface.h"
#include "esp_wn_models.h"
#include "model_path.h"

namespace {

srmodel_list_t* models = nullptr;
const esp_wn_iface_t* wakenet = nullptr;
model_iface_data_t* model_data = nullptr;
int chunk = 0;
std::vector<int16_t> pending;
const char* phrase = "Hi ESP";

}  // namespace

bool WakeWordInit() {
    if (model_data != nullptr && wakenet != nullptr) {
        return true;
    }
    models = esp_srmodel_init("model");
    if (models == nullptr) {
        ESP_LOGW(TAG, "wake model partition missing");
        return false;
    }
    char* name = esp_srmodel_filter(models, ESP_WN_PREFIX, "hiesp");
    if (name == nullptr) {
        name = esp_srmodel_filter(models, ESP_WN_PREFIX, nullptr);
    }
    if (name == nullptr) {
        ESP_LOGW(TAG, "no WakeNet model packed");
        return false;
    }
    wakenet = esp_wn_handle_from_name(name);
    if (wakenet == nullptr) {
        ESP_LOGW(TAG, "WakeNet handle missing for %s", name);
        return false;
    }
    // DET_MODE_95 keeps the working set in PSRAM, which this board has.
    model_data = wakenet->create(name, DET_MODE_95);
    if (model_data == nullptr) {
        ESP_LOGW(TAG, "WakeNet create failed");
        return false;
    }
    chunk = wakenet->get_samp_chunksize(model_data);
    if (chunk <= 0 || chunk > 2048) {
        ESP_LOGW(TAG, "WakeNet chunk size %d rejected", chunk);
        return false;
    }
    pending.reserve(chunk * 2);
    char* word = esp_wn_wakeword_from_name(name);
    if (word != nullptr && word[0] != '\0') {
        phrase = "Hi ESP";
    }
    ESP_LOGI(TAG, "wake word ready: %s (%s), chunk %d", phrase, name, chunk);
    return true;
}

bool WakeWordReady() { return model_data != nullptr && wakenet != nullptr; }

const char* WakeWordPhrase() { return phrase; }

bool WakeWordFeed(const int16_t* samples, int count) {
    if (!WakeWordReady() || samples == nullptr || count <= 0) {
        return false;
    }
    pending.insert(pending.end(), samples, samples + count);
    bool detected = false;
    while (static_cast<int>(pending.size()) >= chunk) {
        wakenet_state_t state = wakenet->detect(model_data, pending.data());
        pending.erase(pending.begin(), pending.begin() + chunk);
        if (state == WAKENET_DETECTED) {
            detected = true;
            pending.clear();
            wakenet->clean(model_data);
            break;
        }
    }
    return detected;
}

void WakeWordReset() {
    pending.clear();
    if (WakeWordReady()) {
        wakenet->clean(model_data);
    }
}

#else

bool WakeWordInit() { return false; }
bool WakeWordReady() { return false; }
const char* WakeWordPhrase() { return ""; }
bool WakeWordFeed(const int16_t*, int) { return false; }
void WakeWordReset() {}

#endif
