#include "menu.h"

#include "display.h"

namespace {

const char* kItems[] = {
    "CHARACTERS",
    "LEDGER",
    "TOOLS",
    "TIMERS",
    "SUBTITLES",
    "BENCH MODE",
    "VOLUME",
    "WIFI SETUP",
    "API KEY",
    "DISPLAY",
    "LINK DRIVE",
    "SYNC DRIVE",
    "UPDATE",
    "RESTART",
    "POCKET LOCK",
};
constexpr int kItemCount = 15;
constexpr int kVisible = 7;
int g_sel = 0;
bool g_open = false;

}  // namespace

void MenuOpen() {
    g_open = true;
    g_sel = 0;
}

void MenuClose() { g_open = false; }

bool MenuIsOpen() { return g_open; }

void MenuMove() {
    g_sel = (g_sel + 1) % kItemCount;
}

void MenuActivate() {
    // Activation is handled by the app, which knows how to apply each item.
}

void MenuDraw() {
    DisplayClear(Rgb(8, 6, 4));
    DisplayFillRect(3, 3, 122, 122, Rgb(56, 38, 18));
    DisplayFillRect(6, 6, 116, 116, Rgb(12, 10, 8));
    DisplayText(14, 10, "MENU", Rgb(230, 180, 70), 1);
    int first = 0;
    if (g_sel >= kVisible) {
        first = g_sel - kVisible + 1;
    }
    for (int row = 0; row < kVisible; ++row) {
        int i = first + row;
        if (i >= kItemCount) {
            break;
        }
        int y = 24 + row * 13;
        uint16_t color = (i == g_sel) ? Rgb(80, 220, 90) : Rgb(210, 180, 110);
        if (i == g_sel) {
            DisplayText(10, y, ">", color, 1);
        }
        DisplayText(20, y, kItems[i], color, 1);
    }
}

const char* MenuSelectedName() {
    if (g_sel < 0 || g_sel >= kItemCount) {
        return "";
    }
    return kItems[g_sel];
}

bool MenuVolumeStep(int delta) {
    (void)delta;
    return g_open;
}

int MenuSelected() { return g_sel; }
