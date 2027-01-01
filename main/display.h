#pragma once

#include <cstdint>

// Returns false if the panel or framebuffer could not be started. Callers must
// not abort: a dark screen is recoverable, a reboot loop is not.
bool DisplayInit();
bool DisplayReady();
void DisplaySetBacklight(int percent);
void DisplaySetGap(int x_gap, int y_gap);
void DisplayGetGap(int* x_gap, int* y_gap);
// Cycles the candidate panel offsets and returns the index now showing.
int DisplayCycleGap();
void DisplayDrawOffsetTest();
uint16_t* DisplayFramebuffer();
void DisplayFlush();
void DisplayClear(uint16_t color);
void DisplayPixel(int x, int y, uint16_t color);
void DisplayFillRect(int x, int y, int w, int h, uint16_t color);
void DisplayText(int x, int y, const char* text, uint16_t color, int scale = 1);
int DisplayTextWidth(const char* text, int scale = 1);
uint16_t Rgb(uint8_t r, uint8_t g, uint8_t b);
