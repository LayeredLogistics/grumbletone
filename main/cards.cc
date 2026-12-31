#include "cards.h"

#include "display.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace {

constexpr size_t kMaxCards = 20;
std::vector<InfoCard> g_cards;
int g_index = -1;  // index into g_cards, -1 means hidden
std::string g_ticker;
size_t g_ticker_scroll = 0;

uint16_t BandColor(const std::string& name) {
    std::string n = name;
    for (char& c : n) {
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    }
    if (n == "black") return Rgb(20, 20, 20);
    if (n == "brown") return Rgb(110, 60, 30);
    if (n == "red") return Rgb(190, 30, 24);
    if (n == "orange") return Rgb(220, 110, 20);
    if (n == "yellow") return Rgb(220, 190, 30);
    if (n == "green") return Rgb(30, 140, 50);
    if (n == "blue") return Rgb(30, 70, 180);
    if (n == "violet" || n == "purple") return Rgb(120, 50, 160);
    if (n == "grey" || n == "gray") return Rgb(140, 140, 140);
    if (n == "white") return Rgb(230, 230, 230);
    if (n == "gold") return Rgb(200, 160, 50);
    if (n == "silver") return Rgb(180, 180, 190);
    return Rgb(80, 80, 80);
}

void DrawFrame() {
    DisplayClear(Rgb(10, 8, 6));
    DisplayFillRect(4, 4, 120, 120, Rgb(48, 32, 16));
    DisplayFillRect(7, 7, 114, 114, Rgb(16, 12, 8));
}

void DrawClipped(int x, int y, const std::string& text, uint16_t color, int scale, int max_chars) {
    std::string shown = text;
    if (static_cast<int>(shown.size()) > max_chars) {
        shown = shown.substr(0, max_chars);
    }
    DisplayText(x, y, shown.c_str(), color, scale);
}

}  // namespace

void CardsPush(const InfoCard& card) {
    g_cards.push_back(card);
    if (g_cards.size() > kMaxCards) {
        g_cards.erase(g_cards.begin());
    }
    g_index = static_cast<int>(g_cards.size()) - 1;
}

bool CardsVisible() { return g_index >= 0 && g_index < static_cast<int>(g_cards.size()); }

void CardsDismiss() { g_index = -1; }

void CardsFlip() {
    if (g_cards.empty()) {
        return;
    }
    if (g_index < 0) {
        g_index = static_cast<int>(g_cards.size()) - 1;
        return;
    }
    g_index--;
    if (g_index < 0) {
        g_index = static_cast<int>(g_cards.size()) - 1;
    }
}

const InfoCard* CardsCurrent() {
    if (!CardsVisible()) {
        return nullptr;
    }
    return &g_cards[g_index];
}

void CardsDraw() {
    const InfoCard* card = CardsCurrent();
    if (card == nullptr) {
        return;
    }
    DrawFrame();
    DrawClipped(12, 12, card->title, Rgb(230, 180, 70), 1, 16);

    bool resistor = card->type == "resistor" || !card->bands.empty();
    if (resistor) {
        // Body.
        DisplayFillRect(28, 36, 72, 22, Rgb(196, 164, 110));
        DisplayFillRect(18, 44, 12, 6, Rgb(170, 170, 170));
        DisplayFillRect(98, 44, 12, 6, Rgb(170, 170, 170));
        int n = static_cast<int>(card->bands.size());
        if (n > 6) {
            n = 6;
        }
        for (int i = 0; i < n; ++i) {
            int x = 34 + i * 10;
            DisplayFillRect(x, 36, 5, 22, BandColor(card->bands[i]));
        }
        DrawClipped(16, 68, card->value, Rgb(240, 200, 90), 2, 8);
        DrawClipped(16, 92, card->detail, Rgb(200, 180, 140), 1, 16);
    } else {
        DrawClipped(12, 32, card->value, Rgb(240, 200, 90), 2, 9);
        int y = 56;
        if (!card->detail.empty()) {
            DrawClipped(12, y, card->detail, Rgb(200, 180, 140), 1, 17);
            y += 12;
        }
        for (const auto& line : card->lines) {
            if (y > 104) {
                break;
            }
            DrawClipped(12, y, line, Rgb(210, 200, 170), 1, 17);
            y += 10;
        }
    }
}

void TickerSet(const std::string& chunk) {
    if (chunk.empty()) {
        return;
    }
    g_ticker += chunk;
    if (g_ticker.size() > 240) {
        g_ticker.erase(0, g_ticker.size() - 240);
    }
}

void TickerClear() {
    g_ticker.clear();
    g_ticker_scroll = 0;
}

void TickerDraw(uint32_t t_ms) {
    if (g_ticker.empty()) {
        return;
    }
    DisplayFillRect(0, 118, 128, 10, Rgb(28, 16, 6));
    int width = DisplayTextWidth(g_ticker.c_str(), 1);
    int x = 2;
    if (width > 124) {
        g_ticker_scroll = (t_ms / 40) % (width + 20);
        x = 128 - static_cast<int>(g_ticker_scroll);
    }
    DisplayText(x, 119, g_ticker.c_str(), Rgb(240, 176, 64), 1);
}
