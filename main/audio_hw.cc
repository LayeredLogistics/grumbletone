#include "audio_hw.h"

#include "pins.h"

#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/i2s_std.h>
#include <esp_codec_dev.h>
#include <esp_codec_dev_defaults.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstdint>

#define TAG "audio_hw"

namespace {
i2c_master_bus_handle_t i2c_bus = nullptr;
i2s_chan_handle_t tx_handle = nullptr;
i2s_chan_handle_t rx_handle = nullptr;
const audio_codec_data_if_t* data_if = nullptr;
const audio_codec_ctrl_if_t* ctrl_if = nullptr;
const audio_codec_if_t* codec_if = nullptr;
const audio_codec_gpio_if_t* gpio_if = nullptr;
esp_codec_dev_handle_t dev = nullptr;
int volume = 70;
bool ready = false;
int16_t stereo_tx[512 * 2];
int16_t stereo_rx[512 * 2];
int write_fail_logs = 0;
int read_fail_logs = 0;

void LogDmaHeap(const char* when) {
    ESP_LOGI(TAG, "%s dma_internal free=%u largest=%u internal free=%u largest=%u", when,
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(
                 heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
}

void HoldAmpOn() {
    gpio_set_level(AUDIO_CODEC_PA_PIN, 1);
}

bool ChannelRunning(i2s_chan_handle_t handle) {
    if (handle == nullptr) {
        return false;
    }
    i2s_chan_info_t info = {};
    if (i2s_channel_get_info(handle, &info) != ESP_OK) {
        return false;
    }
    return true;
}

void EnsureChannelsRunning() {
    // Codec open owns enable/disable. If a later reconfig left a channel ready
    // but stopped, start it again so playback is not stuck silent.
    if (tx_handle) {
        esp_err_t err = i2s_channel_enable(tx_handle);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "I2S TX enable: %s", esp_err_to_name(err));
        }
    }
    if (rx_handle) {
        esp_err_t err = i2s_channel_enable(rx_handle);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "I2S RX enable: %s", esp_err_to_name(err));
        }
    }
}
}  // namespace

bool AudioHwReady() { return ready; }

bool AudioHwInit() {
    ready = false;
    LogDmaHeap("before I2S");
    void* dma_probe = heap_caps_malloc(4096, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (dma_probe == nullptr) {
        ESP_LOGE(TAG, "DMA internal probe alloc failed");
        LogDmaHeap("dma probe failed");
    } else {
        ESP_LOGI(TAG, "DMA internal probe ok ptr=%p", dma_probe);
        heap_caps_free(dma_probe);
    }

    i2c_master_bus_config_t i2c_bus_cfg = {};
    i2c_bus_cfg.i2c_port = I2C_NUM_0;
    i2c_bus_cfg.sda_io_num = AUDIO_CODEC_I2C_SDA_PIN;
    i2c_bus_cfg.scl_io_num = AUDIO_CODEC_I2C_SCL_PIN;
    i2c_bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c_bus_cfg.glitch_ignore_cnt = 7;
    i2c_bus_cfg.flags.enable_internal_pullup = true;
    if (i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus) != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus init failed");
        return false;
    }

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = 240;
    chan_cfg.auto_clear = true;
    if (i2s_new_channel(&chan_cfg, &tx_handle, &rx_handle) != ESP_OK) {
        ESP_LOGE(TAG, "I2S channel init failed");
        LogDmaHeap("I2S channel alloc failed");
        return false;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg =
            {
                .mclk = AUDIO_I2S_GPIO_MCLK,
                .bclk = AUDIO_I2S_GPIO_BCLK,
                .ws = AUDIO_I2S_GPIO_WS,
                .dout = AUDIO_I2S_GPIO_DOUT,
                .din = AUDIO_I2S_GPIO_DIN,
                .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
            },
    };
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    // Leave the channels ready but disabled. esp_codec_dev_open reconfigs the
    // slots and then enables TX and RX. Enabling here first made that reconfig
    // race the running DMA engine.
    if (i2s_channel_init_std_mode(tx_handle, &std_cfg) != ESP_OK ||
        i2s_channel_init_std_mode(rx_handle, &std_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "I2S start failed");
        LogDmaHeap("I2S std init failed");
        return false;
    }
    LogDmaHeap("after I2S DMA alloc");
    ESP_LOGI(TAG, "I2S DMA stays in internal RAM (driver caps INTERNAL|DMA)");

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = rx_handle,
        .tx_handle = tx_handle,
        .clk_src = 0,
    };
    data_if = audio_codec_new_i2s_data(&i2s_cfg);

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = I2C_NUM_0,
        .addr = AUDIO_CODEC_ES8311_ADDR,
        .bus_handle = i2c_bus,
    };
    ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    if (data_if == nullptr || ctrl_if == nullptr) {
        ESP_LOGE(TAG, "codec interface init failed");
        return false;
    }

    // Hold the ES8311 digital blocks in reset briefly, matching the xiaozhi
    // AIPI Lite bring-up sequence.
    uint8_t reset_value = 0x1F;
    ctrl_if->write_reg(ctrl_if, 0x00, 1, &reset_value, 1);
    vTaskDelay(pdMS_TO_TICKS(5));

    gpio_if = audio_codec_new_gpio();
    es8311_codec_cfg_t es8311_cfg = {};
    es8311_cfg.ctrl_if = ctrl_if;
    es8311_cfg.gpio_if = gpio_if;
    es8311_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH;
    // Own GPIO9 here. The codec driver also claims pa_pin, and a second claim
    // logs "gpio conflict" and can leave the NS4150 amp disabled.
    es8311_cfg.pa_pin = -1;
    es8311_cfg.pa_reverted = false;  // AIPI Lite NS4150 enable is active high.
    // xiaozhi's AIPI Lite bring-up leaves MCLK unused and clocks the codec from BCLK.
    es8311_cfg.use_mclk = false;
    es8311_cfg.hw_gain.pa_voltage = 5.0;
    es8311_cfg.hw_gain.codec_dac_voltage = 3.3;
    codec_if = es8311_codec_new(&es8311_cfg);
    if (codec_if == nullptr) {
        ESP_LOGE(TAG, "ES8311 init failed");
        return false;
    }

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN_OUT,
        .codec_if = codec_if,
        .data_if = data_if,
    };
    dev = esp_codec_dev_new(&dev_cfg);
    // Stereo Philips slots match the ES8311 DAC/ADC path. Mono open rewrote the
    // slot mask to left-only and made later writes easy to mis-size.
    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 2,
        .channel_mask = 0,
        .sample_rate = AUDIO_SAMPLE_RATE,
        .mclk_multiple = 0,
    };
    if (dev == nullptr || esp_codec_dev_open(dev, &fs) != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "ES8311 open failed");
        return false;
    }
    EnsureChannelsRunning();
    esp_codec_dev_set_in_gain(dev, 30.0);
    esp_codec_dev_set_out_vol(dev, volume);
    esp_codec_dev_set_out_mute(dev, false);

    gpio_config_t pa = {};
    pa.mode = GPIO_MODE_OUTPUT;
    pa.pin_bit_mask = 1ULL << AUDIO_CODEC_PA_PIN;
    gpio_config(&pa);
    HoldAmpOn();
    gpio_set_drive_capability(AUDIO_CODEC_PA_PIN, GPIO_DRIVE_CAP_2);
    ready = true;
    ESP_LOGI(TAG,
             "ES8311 open: %d Hz, 16-bit stereo, I2S MCLK %d BCLK %d WS %d DOUT %d DIN %d, use_mclk=0",
             AUDIO_SAMPLE_RATE, AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS,
             AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN);
    ESP_LOGI(TAG, "amp enable GPIO%d level=%d (1=on), DAC unmuted, volume=%d, tx=%d rx=%d",
             AUDIO_CODEC_PA_PIN, gpio_get_level(AUDIO_CODEC_PA_PIN), volume,
             ChannelRunning(tx_handle) ? 1 : 0, ChannelRunning(rx_handle) ? 1 : 0);
    return true;
}

bool AudioHwAmpEnabled() {
    return gpio_get_level(AUDIO_CODEC_PA_PIN) == 1;
}

void AudioHwSetVolume(int v) {
    if (v < 0) {
        v = 0;
    }
    if (v > 100) {
        v = 100;
    }
    volume = v;
    if (dev) {
        esp_codec_dev_set_out_vol(dev, volume);
        esp_codec_dev_set_out_mute(dev, false);
    }
    HoldAmpOn();
    ESP_LOGI(TAG, "volume=%d mute=0 amp=%d", volume, AudioHwAmpEnabled() ? 1 : 0);
}

int AudioHwRead(int16_t* dest, int samples) {
    if (dev == nullptr || dest == nullptr || samples <= 0) {
        return 0;
    }
    if (samples > 512) {
        samples = 512;
    }
    HoldAmpOn();
    int want = samples * 2 * static_cast<int>(sizeof(int16_t));
    int err = esp_codec_dev_read(dev, stereo_rx, want);
    if (err != ESP_CODEC_DEV_OK) {
        if (read_fail_logs < 8 || (read_fail_logs % 50) == 0) {
            ESP_LOGW(TAG, "I2S read failed err=%d amp=%d", err, AudioHwAmpEnabled() ? 1 : 0);
        }
        read_fail_logs++;
        EnsureChannelsRunning();
        return 0;
    }
    for (int i = 0; i < samples; ++i) {
        dest[i] = stereo_rx[i * 2];
    }
    return samples;
}

int AudioHwWrite(const int16_t* data, int samples) {
    if (dev == nullptr || data == nullptr || samples <= 0) {
        return 0;
    }
    if (samples > 512) {
        samples = 512;
    }
    HoldAmpOn();
    for (int i = 0; i < samples; ++i) {
        stereo_tx[i * 2] = data[i];
        stereo_tx[i * 2 + 1] = data[i];
    }
    int bytes = samples * 2 * static_cast<int>(sizeof(int16_t));
    int err = esp_codec_dev_write(dev, stereo_tx, bytes);
    if (err != ESP_CODEC_DEV_OK) {
        if (write_fail_logs < 8 || (write_fail_logs % 50) == 0) {
            ESP_LOGE(TAG, "I2S write failed err=%d samples=%d amp=%d", err, samples,
                     AudioHwAmpEnabled() ? 1 : 0);
        }
        write_fail_logs++;
        EnsureChannelsRunning();
        return 0;
    }
    return samples;
}
