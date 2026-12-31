#include "sketch.h"

#include "display.h"

#include <cJSON.h>

#include <algorithm>
#include <cctype>
#include <cmath>

namespace {

constexpr int kMaxElements = 24;
constexpr int kMaxPoints = 16;
constexpr int kMaxText = 16;

std::string Lower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

int Clampi(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

int JsonInt(const cJSON* obj, const char* key, int fallback) {
    const cJSON* item = obj ? cJSON_GetObjectItem(obj, key) : nullptr;
    return cJSON_IsNumber(item) ? item->valueint : fallback;
}

std::string JsonStr(const cJSON* obj, const char* key) {
    const cJSON* item = obj ? cJSON_GetObjectItem(obj, key) : nullptr;
    return cJSON_IsString(item) ? item->valuestring : "";
}

bool KnownColor(const std::string& name) {
    return name == "amber" || name == "brass" || name == "green" || name == "cream" ||
           name == "red" || name == "dim" || name == "ink";
}

uint16_t Palette(const std::string& name) {
    if (name == "brass") return Rgb(196, 150, 72);
    if (name == "green") return Rgb(70, 210, 90);
    if (name == "cream") return Rgb(236, 214, 160);
    if (name == "red") return Rgb(220, 48, 36);
    if (name == "dim") return Rgb(120, 96, 64);
    if (name == "ink") return Rgb(16, 12, 8);
    return Rgb(240, 180, 70);
}

void Stamp(int x, int y, int w, uint16_t color) {
    int r = w / 2;
    for (int yy = y - r; yy <= y - r + w - 1; ++yy) {
        for (int xx = x - r; xx <= x - r + w - 1; ++xx) {
            DisplayPixel(xx, yy, color);
        }
    }
}

void Line(int x0, int y0, int x1, int y1, uint16_t color, int w) {
    int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (true) {
        Stamp(x0, y0, w, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

void Circle(int cx, int cy, int r, uint16_t color, int w, bool fill) {
    if (r < 1) r = 1;
    if (fill) {
        for (int y = -r; y <= r; ++y) {
            int span = static_cast<int>(std::sqrt(static_cast<float>(r * r - y * y)));
            DisplayFillRect(cx - span, cy + y, span * 2 + 1, 1, color);
        }
        return;
    }
    for (int a = 0; a < 360; a += 3) {
        float rad = a * 3.1415926f / 180.f;
        Stamp(cx + static_cast<int>(std::cos(rad) * r), cy - static_cast<int>(std::sin(rad) * r), w,
              color);
    }
}

void Arc(int cx, int cy, int r, int a0, int a1, uint16_t color, int w) {
    if (r < 1) r = 1;
    a0 = ((a0 % 360) + 360) % 360;
    a1 = ((a1 % 360) + 360) % 360;
    int a = a0;
    for (int guard = 0; guard < 130; ++guard) {
        float rad = a * 3.1415926f / 180.f;
        Stamp(cx + static_cast<int>(std::cos(rad) * r), cy - static_cast<int>(std::sin(rad) * r), w,
              color);
        if (a == a1) break;
        a = (a + 3) % 360;
    }
}

void Arrow(int x0, int y0, int x1, int y1, uint16_t color, int w) {
    Line(x0, y0, x1, y1, color, w);
    float ang = std::atan2(static_cast<float>(y1 - y0), static_cast<float>(x1 - x0));
    Line(x1, y1, x1 - static_cast<int>(std::cos(ang - 0.5f) * 7),
         y1 - static_cast<int>(std::sin(ang - 0.5f) * 7), color, w);
    Line(x1, y1, x1 - static_cast<int>(std::cos(ang + 0.5f) * 7),
         y1 - static_cast<int>(std::sin(ang + 0.5f) * 7), color, w);
}

bool Horizontal(const std::string& dir) { return dir != "v"; }

void Resistor(int x, int y, int len, bool horiz, uint16_t color, int w) {
    if (len < 16) len = 16;
    int half = len / 2;
    if (horiz) {
        Line(x - half, y, x - half + 4, y, color, w);
        int x0 = x - half + 4;
        int step = std::max(3, (len - 8) / 6);
        int px = x0;
        int py = y;
        for (int i = 0; i < 6; ++i) {
            int nx = x0 + (i + 1) * step;
            int ny = y + ((i % 2 == 0) ? -4 : 4);
            Line(px, py, nx, ny, color, w);
            px = nx;
            py = ny;
        }
        Line(px, py, x + half, y, color, w);
    } else {
        Line(x, y - half, x, y - half + 4, color, w);
        int y0 = y - half + 4;
        int step = std::max(3, (len - 8) / 6);
        int px = x;
        int py = y0;
        for (int i = 0; i < 6; ++i) {
            int ny = y0 + (i + 1) * step;
            int nx = x + ((i % 2 == 0) ? -4 : 4);
            Line(px, py, nx, ny, color, w);
            px = nx;
            py = ny;
        }
        Line(px, py, x, y + half, color, w);
    }
}

void Capacitor(int x, int y, bool horiz, uint16_t color, int w) {
    if (horiz) {
        Line(x - 12, y, x - 3, y, color, w);
        Line(x + 3, y, x + 12, y, color, w);
        Line(x - 3, y - 7, x - 3, y + 7, color, w);
        Line(x + 3, y - 7, x + 3, y + 7, color, w);
    } else {
        Line(x, y - 12, x, y - 3, color, w);
        Line(x, y + 3, x, y + 12, color, w);
        Line(x - 7, y - 3, x + 7, y - 3, color, w);
        Line(x - 7, y + 3, x + 7, y + 3, color, w);
    }
}

void Ground(int x, int y, uint16_t color, int w) {
    Line(x, y, x, y + 6, color, w);
    Line(x - 8, y + 6, x + 8, y + 6, color, w);
    Line(x - 5, y + 9, x + 5, y + 9, color, w);
    Line(x - 2, y + 12, x + 2, y + 12, color, w);
}

void Diode(int x, int y, bool horiz, bool led, uint16_t color, int w) {
    if (horiz) {
        Line(x - 12, y, x - 6, y, color, w);
        Line(x + 6, y, x + 12, y, color, w);
        Line(x - 6, y - 6, x - 6, y + 6, color, w);
        Line(x - 6, y - 6, x + 5, y, color, w);
        Line(x - 6, y + 6, x + 5, y, color, w);
        Line(x + 6, y - 6, x + 6, y + 6, color, w);
        if (led) {
            Line(x + 2, y - 8, x + 7, y - 13, color, 1);
            Line(x + 6, y - 7, x + 11, y - 12, color, 1);
        }
    } else {
        Line(x, y - 12, x, y - 6, color, w);
        Line(x, y + 6, x, y + 12, color, w);
        Line(x - 6, y - 6, x + 6, y - 6, color, w);
        Line(x - 6, y - 6, x, y + 5, color, w);
        Line(x + 6, y - 6, x, y + 5, color, w);
        Line(x - 6, y + 6, x + 6, y + 6, color, w);
        if (led) {
            Line(x + 8, y - 2, x + 13, y - 7, color, 1);
            Line(x + 7, y + 2, x + 12, y - 3, color, 1);
        }
    }
}

void Battery(int x, int y, bool horiz, uint16_t color, int w) {
    if (horiz) {
        Line(x - 12, y, x - 4, y, color, w);
        Line(x + 4, y, x + 12, y, color, w);
        Line(x - 4, y - 8, x - 4, y + 8, color, w);
        Line(x + 3, y - 4, x + 3, y + 4, color, w);
    } else {
        Line(x, y - 12, x, y - 4, color, w);
        Line(x, y + 4, x, y + 12, color, w);
        Line(x - 8, y - 4, x + 8, y - 4, color, w);
        Line(x - 4, y + 3, x + 4, y + 3, color, w);
    }
}

void Switch(int x, int y, bool horiz, bool closed, uint16_t color, int w) {
    if (horiz) {
        Line(x - 14, y, x - 8, y, color, w);
        Line(x + 8, y, x + 14, y, color, w);
        Circle(x - 8, y, 2, color, 1, true);
        Circle(x + 8, y, 2, color, 1, true);
        Line(x - 8, y, closed ? x + 8 : x + 6, closed ? y : y - 8, color, w);
    } else {
        Line(x, y - 14, x, y - 8, color, w);
        Line(x, y + 8, x, y + 14, color, w);
        Circle(x, y - 8, 2, color, 1, true);
        Circle(x, y + 8, 2, color, 1, true);
        Line(x, y - 8, closed ? x : x + 8, closed ? y + 8 : y + 6, color, w);
    }
}

void AddXY(cJSON* out, const cJSON* in, const char* key, int fallback) {
    cJSON_AddNumberToObject(out, key, Clampi(JsonInt(in, key, fallback), 0, 127));
}

cJSON* CleanElement(const cJSON* in) {
    if (!cJSON_IsObject(in)) {
        return nullptr;
    }
    std::string op = Lower(JsonStr(in, "op"));
    if (op.empty()) {
        return nullptr;
    }
    bool force_led = false;
    if (op == "polyline") {
        op = "poly";
    } else if (op == "capacitor") {
        op = "cap";
    } else if (op == "ground") {
        op = "gnd";
    } else if (op == "label") {
        op = "text";
    } else if (op == "led") {
        op = "diode";
        force_led = true;
    }
    cJSON* out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "op", op.c_str());
    std::string color = Lower(JsonStr(in, "c"));
    cJSON_AddStringToObject(out, "c", KnownColor(color) ? color.c_str() : "amber");
    cJSON_AddNumberToObject(out, "w", Clampi(JsonInt(in, "w", 2), 1, 3));

    if (op == "line" || op == "arrow") {
        AddXY(out, in, "x1", 0);
        AddXY(out, in, "y1", 0);
        AddXY(out, in, "x2", 0);
        AddXY(out, in, "y2", 0);
    } else if (op == "poly") {
        cJSON* pts = cJSON_AddArrayToObject(out, "pts");
        const cJSON* src = cJSON_GetObjectItem(in, "pts");
        int n = 0;
        const cJSON* p = nullptr;
        cJSON_ArrayForEach(p, src) {
            if (!cJSON_IsNumber(p) || n >= kMaxPoints * 2) {
                continue;
            }
            cJSON_AddItemToArray(pts, cJSON_CreateNumber(Clampi(p->valueint, 0, 127)));
            n++;
        }
        if ((n % 2) != 0 && n > 0) {
            cJSON_DeleteItemFromArray(pts, n - 1);
            n--;
        }
        if (n < 4) {
            cJSON_Delete(out);
            return nullptr;
        }
    } else if (op == "rect") {
        int x = Clampi(JsonInt(in, "x", 0), 0, 126);
        int y = Clampi(JsonInt(in, "y", 0), 0, 126);
        int rw = Clampi(JsonInt(in, "w", JsonInt(in, "width", 8)), 1, 127);
        int rh = Clampi(JsonInt(in, "h", JsonInt(in, "height", 8)), 1, 127);
        if (x + rw > 128) {
            rw = 128 - x;
        }
        if (y + rh > 128) {
            rh = 128 - y;
        }
        cJSON_AddNumberToObject(out, "x", x);
        cJSON_AddNumberToObject(out, "y", y);
        cJSON_DeleteItemFromObject(out, "w");
        cJSON_AddNumberToObject(out, "w", rw);
        cJSON_AddNumberToObject(out, "h", rh);
        cJSON_AddBoolToObject(out, "fill", cJSON_IsTrue(cJSON_GetObjectItem(in, "fill")));
        cJSON_AddNumberToObject(out, "sw", Clampi(JsonInt(in, "sw", 2), 1, 3));
    } else if (op == "circle") {
        AddXY(out, in, "x", 64);
        AddXY(out, in, "y", 64);
        cJSON_AddNumberToObject(out, "r", Clampi(JsonInt(in, "r", 6), 1, 60));
        cJSON_AddBoolToObject(out, "fill", cJSON_IsTrue(cJSON_GetObjectItem(in, "fill")));
    } else if (op == "arc") {
        AddXY(out, in, "x", 64);
        AddXY(out, in, "y", 64);
        cJSON_AddNumberToObject(out, "r", Clampi(JsonInt(in, "r", 8), 1, 60));
        cJSON_AddNumberToObject(out, "a0", JsonInt(in, "a0", 0));
        cJSON_AddNumberToObject(out, "a1", JsonInt(in, "a1", 180));
    } else if (op == "text") {
        AddXY(out, in, "x", 4);
        AddXY(out, in, "y", 4);
        std::string s = JsonStr(in, "s");
        if (s.empty()) {
            cJSON_Delete(out);
            return nullptr;
        }
        if (static_cast<int>(s.size()) > kMaxText) {
            s.resize(kMaxText);
        }
        cJSON_AddStringToObject(out, "s", s.c_str());
        cJSON_AddStringToObject(out, "size", Lower(JsonStr(in, "size")) == "large" ? "large" : "tiny");
    } else if (op == "resistor" || op == "cap" || op == "diode" || op == "battery" ||
               op == "switch") {
        AddXY(out, in, "x", 64);
        AddXY(out, in, "y", 64);
        cJSON_AddStringToObject(out, "dir", Lower(JsonStr(in, "dir")) == "v" ? "v" : "h");
        if (op == "resistor") {
            cJSON_AddNumberToObject(out, "len", Clampi(JsonInt(in, "len", 28), 16, 80));
        }
        if (op == "diode") {
            cJSON_AddBoolToObject(out, "led",
                                  force_led || cJSON_IsTrue(cJSON_GetObjectItem(in, "led")));
        }
        if (op == "switch") {
            cJSON_AddBoolToObject(out, "closed", cJSON_IsTrue(cJSON_GetObjectItem(in, "closed")));
        }
    } else if (op == "gnd") {
        cJSON_AddNumberToObject(out, "x", Clampi(JsonInt(in, "x", 64), 0, 127));
        cJSON_AddNumberToObject(out, "y", Clampi(JsonInt(in, "y", 100), 0, 114));
    } else {
        cJSON_Delete(out);
        return nullptr;
    }
    return out;
}

}  // namespace

std::string ParseSketch(const std::string& args_json, std::string& error) {
    error.clear();
    cJSON* root = cJSON_Parse(args_json.c_str());
    if (!cJSON_IsObject(root)) {
        if (root) {
            cJSON_Delete(root);
        }
        error = "sketch needs a JSON object";
        return {};
    }

    cJSON* out = cJSON_CreateObject();
    std::string title = JsonStr(root, "title");
    if (title.size() > 16) {
        title.resize(16);
    }
    if (!title.empty()) {
        cJSON_AddStringToObject(out, "title", title.c_str());
    }
    std::string bg = Lower(JsonStr(root, "bg"));
    cJSON_AddStringToObject(out, "bg", bg == "dim" ? "dim" : "ink");

    cJSON* draw = cJSON_AddArrayToObject(out, "draw");
    const cJSON* src = cJSON_GetObjectItem(root, "draw");
    int kept = 0;
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, src) {
        if (kept >= kMaxElements) {
            break;
        }
        cJSON* clean = CleanElement(item);
        if (clean) {
            cJSON_AddItemToArray(draw, clean);
            kept++;
        }
    }
    cJSON_Delete(root);
    if (kept == 0) {
        cJSON_Delete(out);
        error = "sketch has no drawable elements";
        return {};
    }

    char* printed = cJSON_PrintUnformatted(out);
    std::string result = printed ? printed : "";
    if (printed) {
        cJSON_free(printed);
    }
    cJSON_Delete(out);
    if (result.empty()) {
        error = "sketch could not be stored";
    }
    return result;
}

void DrawSketch(const std::string& sketch_json) {
    cJSON* root = cJSON_Parse(sketch_json.c_str());
    std::string bg = root ? JsonStr(root, "bg") : "ink";
    DisplayClear(bg == "dim" ? Rgb(42, 28, 16) : Rgb(16, 12, 8));
    uint16_t frame = Rgb(196, 150, 72);
    DisplayFillRect(0, 0, 128, 1, frame);
    DisplayFillRect(0, 127, 128, 1, frame);
    DisplayFillRect(0, 0, 1, 128, frame);
    DisplayFillRect(127, 0, 1, 128, frame);

    const cJSON* draw = root ? cJSON_GetObjectItem(root, "draw") : nullptr;
    const cJSON* el = nullptr;
    cJSON_ArrayForEach(el, draw) {
        std::string op = JsonStr(el, "op");
        uint16_t color = Palette(JsonStr(el, "c"));
        int w = Clampi(JsonInt(el, "w", 2), 1, 3);
        if (op == "line") {
            Line(JsonInt(el, "x1", 0), JsonInt(el, "y1", 0), JsonInt(el, "x2", 0),
                 JsonInt(el, "y2", 0), color, w);
        } else if (op == "arrow") {
            Arrow(JsonInt(el, "x1", 0), JsonInt(el, "y1", 0), JsonInt(el, "x2", 0),
                  JsonInt(el, "y2", 0), color, w);
        } else if (op == "poly") {
            const cJSON* pts = cJSON_GetObjectItem(el, "pts");
            int n = cJSON_GetArraySize(pts);
            for (int i = 0; i + 3 < n; i += 2) {
                const cJSON* x0 = cJSON_GetArrayItem(pts, i);
                const cJSON* y0 = cJSON_GetArrayItem(pts, i + 1);
                const cJSON* x1 = cJSON_GetArrayItem(pts, i + 2);
                const cJSON* y1 = cJSON_GetArrayItem(pts, i + 3);
                if (cJSON_IsNumber(x0) && cJSON_IsNumber(y0) && cJSON_IsNumber(x1) &&
                    cJSON_IsNumber(y1)) {
                    Line(x0->valueint, y0->valueint, x1->valueint, y1->valueint, color, w);
                }
            }
        } else if (op == "rect") {
            int x = JsonInt(el, "x", 0);
            int y = JsonInt(el, "y", 0);
            int rw = JsonInt(el, "w", 8);
            int rh = JsonInt(el, "h", 8);
            int sw = Clampi(JsonInt(el, "sw", 2), 1, 3);
            if (cJSON_IsTrue(cJSON_GetObjectItem(el, "fill"))) {
                DisplayFillRect(x, y, rw, rh, color);
            } else {
                int x2 = x + rw - 1;
                int y2 = y + rh - 1;
                Line(x, y, x2, y, color, sw);
                Line(x, y2, x2, y2, color, sw);
                Line(x, y, x, y2, color, sw);
                Line(x2, y, x2, y2, color, sw);
            }
        } else if (op == "circle") {
            Circle(JsonInt(el, "x", 64), JsonInt(el, "y", 64), JsonInt(el, "r", 6), color, w,
                   cJSON_IsTrue(cJSON_GetObjectItem(el, "fill")));
        } else if (op == "arc") {
            Arc(JsonInt(el, "x", 64), JsonInt(el, "y", 64), JsonInt(el, "r", 8),
                JsonInt(el, "a0", 0), JsonInt(el, "a1", 180), color, w);
        } else if (op == "text") {
            std::string shown = JsonStr(el, "s");
            bool large = JsonStr(el, "size") == "large";
            int max_chars = large ? 10 : 16;
            if (static_cast<int>(shown.size()) > max_chars) {
                shown.resize(max_chars);
            }
            DisplayText(JsonInt(el, "x", 4), JsonInt(el, "y", 4), shown.c_str(), color,
                        large ? 2 : 1);
        } else if (op == "resistor") {
            Resistor(JsonInt(el, "x", 64), JsonInt(el, "y", 64), JsonInt(el, "len", 28),
                     Horizontal(JsonStr(el, "dir")), color, w);
        } else if (op == "cap") {
            Capacitor(JsonInt(el, "x", 64), JsonInt(el, "y", 64), Horizontal(JsonStr(el, "dir")),
                      color, w);
        } else if (op == "gnd") {
            Ground(JsonInt(el, "x", 64), JsonInt(el, "y", 100), color, w);
        } else if (op == "diode") {
            Diode(JsonInt(el, "x", 64), JsonInt(el, "y", 64), Horizontal(JsonStr(el, "dir")),
                  cJSON_IsTrue(cJSON_GetObjectItem(el, "led")), color, w);
        } else if (op == "battery") {
            Battery(JsonInt(el, "x", 64), JsonInt(el, "y", 64), Horizontal(JsonStr(el, "dir")),
                    color, w);
        } else if (op == "switch") {
            Switch(JsonInt(el, "x", 64), JsonInt(el, "y", 64), Horizontal(JsonStr(el, "dir")),
                   cJSON_IsTrue(cJSON_GetObjectItem(el, "closed")), color, w);
        }
    }

    std::string title = root ? JsonStr(root, "title") : "";
    if (!title.empty()) {
        DisplayFillRect(2, 2, 124, 9, bg == "dim" ? Rgb(42, 28, 16) : Rgb(16, 12, 8));
        DisplayText(3, 3, title.c_str(), Rgb(240, 180, 70), 1);
    }
    if (root) {
        cJSON_Delete(root);
    }
}
