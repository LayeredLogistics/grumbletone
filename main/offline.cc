#include "offline.h"

#include "display.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

enum class Page { kList, kResistor, kOhm, kUnits, kCap, kNote };

const char* kTools[] = {"RESISTOR", "OHM LAW", "UNITS", "CAP CODE", "NOTE"};
constexpr int kToolCount = 5;

const char* kColors[] = {"BLACK", "BROWN", "RED", "ORANGE", "YELLOW", "GREEN",
                         "BLUE",  "VIOLET", "GREY", "WHITE", "GOLD", "SILVER"};
constexpr int kColorCount = 12;

const char* kNotes[] = {"CHECK THIS", "MEASURE AGAIN", "ORDER PART", "LOOK UP PART"};
constexpr int kNoteCount = 4;

Page g_page = Page::kList;
bool g_open = false;
int g_sel = 0;
int g_band[5] = {1, 0, 2, 10, 0};  // brown black red gold
int g_band_sel = 0;
int g_bands = 4;
int g_ohm_field = 0;  // 0 solve, 1 V, 2 I, 3 R
int g_solve = 0;      // 0 V, 1 I, 2 R, 3 P
float g_v = 5.f;
float g_i = 0.02f;
float g_r = 250.f;
int g_unit = 0;
float g_unit_in = 1.f;
int g_cap_digit[3] = {1, 0, 4};
int g_cap_sel = 0;
int g_note_sel = 0;

uint16_t Amber() { return Rgb(240, 180, 70); }
uint16_t Cream() { return Rgb(210, 190, 140); }
uint16_t Green() { return Rgb(80, 220, 90); }

void Frame(const char* title) {
    DisplayClear(Rgb(8, 6, 4));
    DisplayFillRect(3, 3, 122, 122, Rgb(56, 38, 18));
    DisplayFillRect(6, 6, 116, 116, Rgb(12, 10, 8));
    DisplayText(12, 10, title, Amber(), 1);
}

std::string FormatOhm(float v) {
    char buf[20];
    if (std::fabs(v) >= 1000.f) {
        snprintf(buf, sizeof(buf), "%.2fk", v / 1000.f);
    } else if (std::fabs(v) >= 10.f) {
        snprintf(buf, sizeof(buf), "%.1f", v);
    } else {
        snprintf(buf, sizeof(buf), "%.3f", v);
    }
    return buf;
}

std::string ResistorValue() {
    int d0 = g_band[0] <= 9 ? g_band[0] : 0;
    int d1 = g_band[1] <= 9 ? g_band[1] : 0;
    double ohms = 0;
    if (g_bands == 5) {
        int d2 = g_band[2] <= 9 ? g_band[2] : 0;
        ohms = (d0 * 100 + d1 * 10 + d2);
    } else {
        ohms = (d0 * 10 + d1);
    }
    int mult = g_bands == 5 ? g_band[3] : g_band[2];
    if (mult == 10) {
        ohms *= 0.1;
    } else if (mult == 11) {
        ohms *= 0.01;
    } else if (mult <= 9) {
        for (int i = 0; i < mult; ++i) {
            ohms *= 10.0;
        }
    }
    char buf[24];
    if (ohms >= 1000000.0) {
        snprintf(buf, sizeof(buf), "%.2fM", ohms / 1000000.0);
    } else if (ohms >= 1000.0) {
        snprintf(buf, sizeof(buf), "%.2fk", ohms / 1000.0);
    } else {
        snprintf(buf, sizeof(buf), "%.1f", ohms);
    }
    return buf;
}

void AppendNote(const char* text) {
    FILE* f = fopen("/store/offline_notes.txt", "a");
    if (!f) {
        return;
    }
    fprintf(f, "%s\n", text);
    fclose(f);
}

}  // namespace

void OfflineInit() {
    g_open = false;
    g_page = Page::kList;
}

bool OfflineActive() { return g_open; }

void OfflineOpen() {
    g_open = true;
    g_page = Page::kList;
    g_sel = 0;
}

void OfflineClose() {
    g_open = false;
    g_page = Page::kList;
}

void OfflineLeftTap() {
    if (!g_open) {
        return;
    }
    if (g_page == Page::kList) {
        g_sel = (g_sel + 1) % kToolCount;
    } else if (g_page == Page::kResistor) {
        g_band_sel = (g_band_sel + 1) % (g_bands + 1);
    } else if (g_page == Page::kOhm) {
        g_ohm_field = (g_ohm_field + 1) % 4;
    } else if (g_page == Page::kUnits) {
        g_unit = (g_unit + 1) % 8;
    } else if (g_page == Page::kCap) {
        g_cap_sel = (g_cap_sel + 1) % 3;
    } else if (g_page == Page::kNote) {
        g_note_sel = (g_note_sel + 1) % kNoteCount;
    }
}

void OfflineRightTap() {
    if (!g_open) {
        return;
    }
    if (g_page == Page::kList) {
        switch (g_sel) {
            case 0: g_page = Page::kResistor; break;
            case 1: g_page = Page::kOhm; break;
            case 2: g_page = Page::kUnits; break;
            case 3: g_page = Page::kCap; break;
            default: g_page = Page::kNote; break;
        }
        return;
    }
    if (g_page == Page::kResistor) {
        if (g_band_sel == g_bands) {
            g_bands = g_bands == 4 ? 5 : 4;
        } else {
            int max = (g_band_sel == g_bands - 1) ? 11 : 9;
            g_band[g_band_sel] = (g_band[g_band_sel] + 1) % (max + 1);
        }
    } else if (g_page == Page::kOhm) {
        if (g_ohm_field == 0) {
            g_solve = (g_solve + 1) % 4;
        } else if (g_ohm_field == 1) {
            g_v += 0.5f;
            if (g_v > 24.f) g_v = 0.5f;
        } else if (g_ohm_field == 2) {
            g_i += 0.01f;
            if (g_i > 1.f) g_i = 0.01f;
        } else {
            g_r *= 2.f;
            if (g_r > 100000.f) g_r = 10.f;
        }
    } else if (g_page == Page::kUnits) {
        g_unit_in *= 2.f;
        if (g_unit_in > 1000.f) {
            g_unit_in = 1.f;
        }
    } else if (g_page == Page::kCap) {
        g_cap_digit[g_cap_sel] = (g_cap_digit[g_cap_sel] + 1) % 10;
    } else if (g_page == Page::kNote) {
        AppendNote(kNotes[g_note_sel]);
    }
}

void OfflineDraw() {
    if (!g_open) {
        return;
    }
    if (g_page == Page::kList) {
        Frame("TOOLS");
        for (int i = 0; i < kToolCount; ++i) {
            uint16_t color = i == g_sel ? Green() : Cream();
            if (i == g_sel) {
                DisplayText(12, 28 + i * 14, ">", color, 1);
            }
            DisplayText(22, 28 + i * 14, kTools[i], color, 1);
        }
        DisplayText(12, 108, "L NEXT  R OPEN", Cream(), 1);
        return;
    }
    if (g_page == Page::kResistor) {
        Frame("RESISTOR");
        for (int i = 0; i < g_bands; ++i) {
            uint16_t color = i == g_band_sel ? Green() : Cream();
            DisplayText(12, 26 + i * 12, kColors[g_band[i]], color, 1);
        }
        DisplayText(12, 26 + g_bands * 12, g_bands == 4 ? "4 BAND" : "5 BAND",
                    g_band_sel == g_bands ? Green() : Cream(), 1);
        std::string value = ResistorValue();
        DisplayText(12, 96, value.c_str(), Amber(), 2);
        return;
    }
    if (g_page == Page::kOhm) {
        Frame("OHM LAW");
        const char* solve[] = {"FIND V", "FIND I", "FIND R", "FIND P"};
        DisplayText(12, 28, solve[g_solve], g_ohm_field == 0 ? Green() : Cream(), 1);
        char line[24];
        snprintf(line, sizeof(line), "V %s", FormatOhm(g_v).c_str());
        DisplayText(12, 44, line, g_ohm_field == 1 ? Green() : Cream(), 1);
        snprintf(line, sizeof(line), "I %s", FormatOhm(g_i).c_str());
        DisplayText(12, 56, line, g_ohm_field == 2 ? Green() : Cream(), 1);
        snprintf(line, sizeof(line), "R %s", FormatOhm(g_r).c_str());
        DisplayText(12, 68, line, g_ohm_field == 3 ? Green() : Cream(), 1);
        float out = 0;
        const char* unit = "V";
        if (g_solve == 0) {
            out = g_i * g_r;
            unit = "V";
        } else if (g_solve == 1) {
            out = g_r > 0 ? g_v / g_r : 0;
            unit = "A";
        } else if (g_solve == 2) {
            out = g_i > 0 ? g_v / g_i : 0;
            unit = "OHM";
        } else {
            out = g_v * g_i;
            unit = "W";
        }
        snprintf(line, sizeof(line), "%s %s", FormatOhm(out).c_str(), unit);
        DisplayText(12, 92, line, Amber(), 1);
        return;
    }
    if (g_page == Page::kUnits) {
        Frame("UNITS");
        struct Conv {
            const char* from;
            const char* to;
            float scale;
            float offset;
        };
        const Conv conv[] = {
            {"V", "mV", 1000.f, 0},
            {"A", "mA", 1000.f, 0},
            {"F", "uF", 1000000.f, 0},
            {"H", "mH", 1000.f, 0},
            {"IN", "MM", 25.4f, 0},
            {"MM", "IN", 1.f / 25.4f, 0},
            {"NM", "INLB", 8.851f, 0},
            {"C", "F", 1.8f, 32.f},
        };
        const Conv& c = conv[g_unit];
        char line[24];
        snprintf(line, sizeof(line), "%s %s", FormatOhm(g_unit_in).c_str(), c.from);
        DisplayText(12, 36, line, Green(), 1);
        float out = g_unit_in * c.scale + c.offset;
        snprintf(line, sizeof(line), "%s %s", FormatOhm(out).c_str(), c.to);
        DisplayText(12, 60, line, Amber(), 2);
        DisplayText(12, 100, "L UNIT  R X2", Cream(), 1);
        return;
    }
    if (g_page == Page::kCap) {
        Frame("CAP CODE");
        char code[8];
        snprintf(code, sizeof(code), "%d%d%d", g_cap_digit[0], g_cap_digit[1], g_cap_digit[2]);
        DisplayText(40, 36, code, g_cap_sel == 0 ? Green() : Amber(), 2);
        // Highlight selected digit by redrawing it.
        char one[2] = {static_cast<char>('0' + g_cap_digit[g_cap_sel]), 0};
        DisplayText(40 + g_cap_sel * 12, 36, one, Green(), 2);
        int pf = (g_cap_digit[0] * 10 + g_cap_digit[1]);
        for (int i = 0; i < g_cap_digit[2]; ++i) {
            pf *= 10;
        }
        char line[24];
        if (pf >= 1000000) {
            snprintf(line, sizeof(line), "%.2f uF", pf / 1000000.f);
        } else if (pf >= 1000) {
            snprintf(line, sizeof(line), "%.1f nF", pf / 1000.f);
        } else {
            snprintf(line, sizeof(line), "%d pF", pf);
        }
        DisplayText(16, 72, line, Amber(), 1);
        DisplayText(12, 100, "L DIGIT R +1", Cream(), 1);
        return;
    }
    Frame("NOTE");
    DisplayText(12, 36, kNotes[g_note_sel], Green(), 1);
    DisplayText(12, 60, "R QUEUES IT", Cream(), 1);
    DisplayText(12, 76, "FOR ONLINE", Cream(), 1);
    std::string queued = OfflineNotesSummary();
    if (!queued.empty()) {
        DisplayText(12, 96, "QUEUED", Amber(), 1);
    }
}

std::string OfflineNotesSummary() {
    FILE* f = fopen("/store/offline_notes.txt", "r");
    if (!f) {
        return {};
    }
    std::string out;
    char buf[80];
    while (fgets(buf, sizeof(buf), f)) {
        out += buf;
        if (out.size() > 600) {
            break;
        }
    }
    fclose(f);
    return out;
}

void OfflineClearNotes() {
    remove("/store/offline_notes.txt");
}
