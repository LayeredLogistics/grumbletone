#include "display.h"

#include "font5x7.h"
#include "pins.h"

#include <driver/ledc.h>
#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <cstdio>
#include <cstring>

#define TAG "display"

namespace {
esp_lcd_panel_handle_t panel = nullptr;
uint16_t* fb = nullptr;
uint16_t* tx = nullptr;
constexpr int kStripRows = 16;
SemaphoreHandle_t draw_mu = nullptr;
int gap_x = 0;
int gap_y = 0;
int gap_index = 0;

struct GapCand {
    int x;
    int y;
};
constexpr GapCand kGaps[] = {{0, 0}, {2, 1}, {1, 2}, {2, 3}, {3, 2}, {0, 32}, {32, 0}, {2, 0}, {0, 2}};
constexpr int kGapCount = sizeof(kGaps) / sizeof(kGaps[0]);

void Lock() {
    if (draw_mu) {
        xSemaphoreTakeRecursive(draw_mu, portMAX_DELAY);
    }
}

void Unlock() {
    if (draw_mu) {
        xSemaphoreGiveRecursive(draw_mu);
    }
}
}  // namespace

void DisplaySetGap(int x_gap, int y_gap) {
    gap_x = x_gap;
    gap_y = y_gap;
    gap_index = 0;
    for (int i = 0; i < kGapCount; ++i) {
        if (kGaps[i].x == gap_x && kGaps[i].y == gap_y) {
            gap_index = i;
            break;
        }
    }
    if (panel) {
        esp_lcd_panel_set_gap(panel, gap_x, gap_y);
    }
    ESP_LOGI(TAG, "panel gap %d,%d", gap_x, gap_y);
}

void DisplayGetGap(int* x_gap, int* y_gap) {
    if (x_gap) *x_gap = gap_x;
    if (y_gap) *y_gap = gap_y;
}

int DisplayCycleGap() {
    gap_index = (gap_index + 1) % kGapCount;
    DisplaySetGap(kGaps[gap_index].x, kGaps[gap_index].y);
    gap_index = 0;
    for (int i = 0; i < kGapCount; ++i) {
        if (kGaps[i].x == gap_x && kGaps[i].y == gap_y) {
            gap_index = i;
            break;
        }
    }
    return gap_index;
}

void DisplayDrawOffsetTest() {
    DisplayClear(Rgb(8, 8, 10));
    uint16_t border = Rgb(240, 240, 220);
    DisplayFillRect(0, 0, DISPLAY_WIDTH, 1, border);
    DisplayFillRect(0, DISPLAY_HEIGHT - 1, DISPLAY_WIDTH, 1, border);
    DisplayFillRect(0, 0, 1, DISPLAY_HEIGHT, border);
    DisplayFillRect(DISPLAY_WIDTH - 1, 0, 1, DISPLAY_HEIGHT, border);
    DisplayFillRect(2, 2, 6, 6, Rgb(220, 40, 40));
    DisplayFillRect(DISPLAY_WIDTH - 8, 2, 6, 6, Rgb(40, 200, 60));
    DisplayFillRect(2, DISPLAY_HEIGHT - 8, 6, 6, Rgb(40, 80, 220));
    DisplayFillRect(DISPLAY_WIDTH - 8, DISPLAY_HEIGHT - 8, 6, 6, Rgb(230, 190, 40));
    char line[22];
    snprintf(line, sizeof(line), "GAP %d,%d", gap_x, gap_y);
    DisplayText(28, 52, line, Rgb(240, 200, 90), 1);
    DisplayText(16, 68, "L NEXT  R SAVE", Rgb(180, 160, 100), 1);
}

uint16_t Rgb(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

bool DisplayReady() { return panel != nullptr && fb != nullptr && tx != nullptr; }

bool DisplayInit() {
    if (draw_mu == nullptr) {
        draw_mu = xSemaphoreCreateRecursiveMutex();
    }
    spi_bus_config_t buscfg = {};
    buscfg.mosi_io_num = DISPLAY_SPI_MOSI_PIN;
    buscfg.miso_io_num = GPIO_NUM_NC;
    buscfg.sclk_io_num = DISPLAY_SPI_SCLK_PIN;
    buscfg.quadwp_io_num = GPIO_NUM_NC;
    buscfg.quadhd_io_num = GPIO_NUM_NC;
    buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
    if (spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO) != ESP_OK) {
        ESP_LOGE(TAG, "SPI bus init failed");
        return false;
    }

    esp_lcd_panel_io_handle_t io = nullptr;
    esp_lcd_panel_io_spi_config_t io_config = {};
    io_config.cs_gpio_num = DISPLAY_SPI_CS_PIN;
    io_config.dc_gpio_num = DISPLAY_SPI_DC_PIN;
    io_config.spi_mode = 0;
    io_config.pclk_hz = DISPLAY_SPI_SCLK_HZ;
    io_config.trans_queue_depth = 10;
    io_config.lcd_cmd_bits = 8;
    io_config.lcd_param_bits = 8;
    if (esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &io) != ESP_OK) {
        ESP_LOGE(TAG, "panel IO init failed");
        return false;
    }

    esp_lcd_panel_dev_config_t panel_config = {};
    panel_config.reset_gpio_num = DISPLAY_SPI_RESET_PIN;
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
    panel_config.bits_per_pixel = 16;
    if (esp_lcd_new_panel_st7789(io, &panel_config, &panel) != ESP_OK ||
        esp_lcd_panel_reset(panel) != ESP_OK || esp_lcd_panel_init(panel) != ESP_OK ||
        esp_lcd_panel_invert_color(panel, DISPLAY_INVERT_COLOR) != ESP_OK ||
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY) != ESP_OK ||
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y) != ESP_OK ||
        esp_lcd_panel_set_gap(panel, gap_x, gap_y) != ESP_OK ||
        esp_lcd_panel_disp_on_off(panel, true) != ESP_OK) {
        ESP_LOGE(TAG, "ST7789 init failed");
        panel = nullptr;
        return false;
    }

    fb = static_cast<uint16_t*>(
        heap_caps_malloc(DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t), MALLOC_CAP_SPIRAM));
    // SPI needs a DMA-capable bounce buffer. A 16-row strip stays in internal RAM;
    // the full frame stays in PSRAM.
    tx = static_cast<uint16_t*>(
        heap_caps_malloc(DISPLAY_WIDTH * kStripRows * sizeof(uint16_t), MALLOC_CAP_DMA));
    if (fb == nullptr || tx == nullptr) {
        ESP_LOGE(TAG, "framebuffer alloc failed");
        panel = nullptr;
        return false;
    }
    DisplayClear(0);
    DisplayFlush();

    ledc_timer_config_t timer = {};
    timer.speed_mode = LEDC_LOW_SPEED_MODE;
    timer.duty_resolution = LEDC_TIMER_10_BIT;
    timer.timer_num = LEDC_TIMER_0;
    timer.freq_hz = 5000;
    timer.clk_cfg = LEDC_AUTO_CLK;
    if (ledc_timer_config(&timer) != ESP_OK) {
        ESP_LOGW(TAG, "backlight timer failed");
    }
    ledc_channel_config_t ch = {};
    ch.gpio_num = DISPLAY_BACKLIGHT_PIN;
    ch.speed_mode = LEDC_LOW_SPEED_MODE;
    ch.channel = LEDC_CHANNEL_0;
    ch.timer_sel = LEDC_TIMER_0;
    ch.duty = 0;
    ch.hpoint = 0;
    if (ledc_channel_config(&ch) != ESP_OK) {
        ESP_LOGW(TAG, "backlight channel failed");
    }
    DisplaySetBacklight(80);
    ESP_LOGI(TAG, "ST7789 ready");
    return true;
}

void DisplaySetBacklight(int percent) {
    if (percent < 0) {
        percent = 0;
    }
    if (percent > 100) {
        percent = 100;
    }
    uint32_t duty = (1023 * percent) / 100;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

uint16_t* DisplayFramebuffer() { return fb; }

void DisplayFlush() {
    Lock();
    if (panel == nullptr || fb == nullptr || tx == nullptr) {
        Unlock();
        return;
    }
    // SPI panels want the high byte first. Send 16-row strips from the DMA buffer.
    for (int y = 0; y < DISPLAY_HEIGHT; y += kStripRows) {
        int rows = DISPLAY_HEIGHT - y;
        if (rows > kStripRows) {
            rows = kStripRows;
        }
        for (int i = 0; i < DISPLAY_WIDTH * rows; ++i) {
            uint16_t c = fb[y * DISPLAY_WIDTH + i];
            tx[i] = static_cast<uint16_t>((c << 8) | (c >> 8));
        }
        // Exclusive end coordinates.
        esp_lcd_panel_draw_bitmap(panel, 0, y, DISPLAY_WIDTH, y + rows, tx);
    }
    Unlock();
}

void DisplayClear(uint16_t color) {
    Lock();
    if (fb == nullptr) {
        Unlock();
        return;
    }
    for (int i = 0; i < DISPLAY_WIDTH * DISPLAY_HEIGHT; ++i) {
        fb[i] = color;
    }
    Unlock();
}

void DisplayPixel(int x, int y, uint16_t color) {
    if ((unsigned)x >= DISPLAY_WIDTH || (unsigned)y >= DISPLAY_HEIGHT) {
        return;
    }
    Lock();
    if (fb) {
        fb[y * DISPLAY_WIDTH + x] = color;
    }
    Unlock();
}

void DisplayFillRect(int x, int y, int w, int h, uint16_t color) {
    Lock();
    for (int yy = y; yy < y + h; ++yy) {
        for (int xx = x; xx < x + w; ++xx) {
            if ((unsigned)xx < DISPLAY_WIDTH && (unsigned)yy < DISPLAY_HEIGHT && fb) {
                fb[yy * DISPLAY_WIDTH + xx] = color;
            }
        }
    }
    Unlock();
}

int DisplayTextWidth(const char* text, int scale) {
    if (text == nullptr) {
        return 0;
    }
    return static_cast<int>(strlen(text)) * 6 * scale;
}

void DisplayText(int x, int y, const char* text, uint16_t color, int scale) {
    if (text == nullptr) {
        return;
    }
    Lock();
    int cx = x;
    for (const char* p = text; *p; ++p) {
        const uint8_t* g = FontGlyph(*p);
        for (int col = 0; col < 5; ++col) {
            uint8_t bits = g[col];
            for (int row = 0; row < 7; ++row) {
                if (bits & (1 << row)) {
                    DisplayFillRect(cx + col * scale, y + row * scale, scale, scale, color);
                }
            }
        }
        cx += 6 * scale;
    }
    Unlock();
}
