#pragma once

// AIPI Lite pin map, taken from xiaozhi-esp32 main/boards/xorigin/aipi-lite
// (MIT) and cross-checked against community dumps of the same board.
//
// Left button  GPIO1  — also the hardware power button. Active low.
// Right button GPIO42 — function button. Active low. This is NOT the ESP32-S3
//                       strap pin. The module BOOT button (GPIO0) is under the
//                       back cover and is only for the ROM bootloader.
// GPIO10 must be driven high early or the board powers off on battery.

#include <driver/gpio.h>

#define AUDIO_SAMPLE_RATE 24000

#define AUDIO_I2S_GPIO_MCLK GPIO_NUM_6
#define AUDIO_I2S_GPIO_WS GPIO_NUM_12
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_14
#define AUDIO_I2S_GPIO_DIN GPIO_NUM_13
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_11

// NS4150 amp enable on the AIPI Lite. Active high. GPIO9 is the pin in the
// xiaozhi AIPI Lite map; nothing else on this board is wired to it.
#define AUDIO_CODEC_PA_PIN GPIO_NUM_9
#define AUDIO_CODEC_I2C_SDA_PIN GPIO_NUM_5
#define AUDIO_CODEC_I2C_SCL_PIN GPIO_NUM_4
#define AUDIO_CODEC_ES8311_ADDR 0x30  // 8-bit form of 0x18, as used by esp_codec_dev

#define DISPLAY_WIDTH 128
#define DISPLAY_HEIGHT 128
#define DISPLAY_MIRROR_X true
#define DISPLAY_MIRROR_Y false
#define DISPLAY_SWAP_XY true
#define DISPLAY_INVERT_COLOR false

#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_3
#define DISPLAY_SPI_SCLK_PIN GPIO_NUM_16
#define DISPLAY_SPI_MOSI_PIN GPIO_NUM_17
#define DISPLAY_SPI_CS_PIN GPIO_NUM_15
#define DISPLAY_SPI_DC_PIN GPIO_NUM_7
#define DISPLAY_SPI_RESET_PIN GPIO_NUM_18
#define DISPLAY_SPI_SCLK_HZ (20 * 1000 * 1000)

#define BUTTON_LEFT_GPIO GPIO_NUM_1
#define BUTTON_RIGHT_GPIO GPIO_NUM_42

#define POWER_CONTROL_PIN GPIO_NUM_10
#define POWER_USB_DETECT_PIN GPIO_NUM_8
#define POWER_ADC_UNIT ADC_UNIT_1
#define POWER_ADC_CHANNEL ADC_CHANNEL_1  // GPIO2

#define STATUS_LED_GPIO GPIO_NUM_46
