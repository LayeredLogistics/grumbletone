#include "display.h"
#include "font5x7.h"

#include <cstring>

namespace {
uint16_t g_fb[128 * 128];
}

uint16_t Rgb(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

bool DisplayInit() { return true; }
bool DisplayReady() { return true; }
void DisplaySetBacklight(int) {}
uint16_t* DisplayFramebuffer() { return g_fb; }
void DisplayFlush() {}

void DisplayClear(uint16_t color) {
    for (uint16_t& pixel : g_fb) {
        pixel = color;
    }
}

void DisplayPixel(int x, int y, uint16_t color) {
    if ((unsigned)x < 128 && (unsigned)y < 128) {
        g_fb[y * 128 + x] = color;
    }
}

void DisplayFillRect(int x, int y, int w, int h, uint16_t color) {
    for (int yy = y; yy < y + h; ++yy) {
        for (int xx = x; xx < x + w; ++xx) {
            DisplayPixel(xx, yy, color);
        }
    }
}

int DisplayTextWidth(const char* text, int scale) {
    return text ? static_cast<int>(strlen(text)) * 6 * scale : 0;
}

void DisplayText(int x, int y, const char* text, uint16_t color, int scale) {
    if (!text) {
        return;
    }
    int cx = x;
    for (const char* p = text; *p; ++p) {
        char ch = *p;
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 32);
        }
        if (ch < 32 || ch > 90) {
            ch = '?';
        }
        const uint8_t* glyph = kFont5x7[ch - 32];
        for (int col = 0; col < 5; ++col) {
            for (int row = 0; row < 7; ++row) {
                if (glyph[col] & (1 << row)) {
                    DisplayFillRect(cx + col * scale, y + row * scale, scale, scale, color);
                }
            }
        }
        cx += 6 * scale;
    }
}
