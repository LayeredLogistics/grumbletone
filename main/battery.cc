#include "battery.h"

#include "pins.h"

#include <driver/gpio.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_log.h>
#include <esp_timer.h>

#define TAG "battery"

namespace {

// Lookup from the xiaozhi AIPI Lite power manager. Raw 12-bit ADC counts.
struct LevelPoint {
    uint16_t adc;
    uint8_t level;
};
constexpr LevelPoint kLevels[] = {{1480, 0}, {1581, 20}, {1663, 40},
                                  {1750, 60}, {1840, 80}, {1980, 100}};

adc_oneshot_unit_handle_t g_adc = nullptr;
bool g_ready = false;
int g_percent = -1;
bool g_charging = false;
int g_samples[4] = {};
int g_sample_n = 0;
int64_t g_last_us = 0;
bool g_low_armed = true;
bool g_crit_armed = true;
bool g_low_alert = false;
bool g_crit_alert = false;

int PercentFromAdc(int adc) {
    if (adc < kLevels[0].adc) {
        return 0;
    }
    if (adc >= kLevels[5].adc) {
        return 100;
    }
    for (int i = 0; i < 5; ++i) {
        if (adc >= kLevels[i].adc && adc < kLevels[i + 1].adc) {
            float ratio = static_cast<float>(adc - kLevels[i].adc) /
                          static_cast<float>(kLevels[i + 1].adc - kLevels[i].adc);
            return kLevels[i].level +
                   static_cast<int>(ratio * (kLevels[i + 1].level - kLevels[i].level));
        }
    }
    return 0;
}

}  // namespace

bool BatteryInit() {
    adc_oneshot_unit_init_cfg_t unit = {};
    unit.unit_id = POWER_ADC_UNIT;
    if (adc_oneshot_new_unit(&unit, &g_adc) != ESP_OK) {
        ESP_LOGW(TAG, "ADC init failed");
        return false;
    }
    adc_oneshot_chan_cfg_t chan = {};
    chan.atten = ADC_ATTEN_DB_12;
    chan.bitwidth = ADC_BITWIDTH_12;
    if (adc_oneshot_config_channel(g_adc, POWER_ADC_CHANNEL, &chan) != ESP_OK) {
        ESP_LOGW(TAG, "ADC channel failed");
        return false;
    }
    g_ready = true;
    BatteryPoll();
    return true;
}

void BatteryPoll() {
    if (!g_ready || g_adc == nullptr) {
        return;
    }
    int64_t now = esp_timer_get_time();
    if (g_last_us != 0 && now - g_last_us < 500000) {
        return;
    }
    g_last_us = now;

    int raw = 0;
    if (adc_oneshot_read(g_adc, POWER_ADC_CHANNEL, &raw) != ESP_OK) {
        return;
    }
    g_samples[g_sample_n % 4] = raw;
    g_sample_n++;
    int n = g_sample_n < 4 ? g_sample_n : 4;
    int sum = 0;
    for (int i = 0; i < n; ++i) {
        sum += g_samples[i];
    }
    g_percent = PercentFromAdc(sum / n);
    g_charging = gpio_get_level(POWER_USB_DETECT_PIN) == 1;

    if (g_charging || g_percent > 35) {
        g_low_armed = true;
    }
    if (g_charging || g_percent > 18) {
        g_crit_armed = true;
    }
    if (!g_charging && g_percent >= 0 && g_percent <= 30 && g_low_armed) {
        g_low_alert = true;
        g_low_armed = false;
    }
    if (!g_charging && g_percent >= 0 && g_percent <= 12 && g_crit_armed) {
        g_crit_alert = true;
        g_crit_armed = false;
    }
}

bool BatteryReady() { return g_ready && g_percent >= 0; }

int BatteryPercent() { return g_percent; }

bool BatteryCharging() { return g_charging; }

bool BatteryTakeLowAlert() {
    bool v = g_low_alert;
    g_low_alert = false;
    return v;
}

bool BatteryTakeCriticalAlert() {
    bool v = g_crit_alert;
    g_crit_alert = false;
    return v;
}
