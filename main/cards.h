#pragma once

#include <string>
#include <vector>

struct InfoCard {
    std::string title;
    std::string value;
    std::string detail;
    std::string type;  // "resistor", "text", "sketch", or empty
    std::vector<std::string> bands;
    std::vector<std::string> lines;
    std::string sketch_json;  // validated show_sketch drawing
};

// Keeps the last 20 cards. The newest is shown until dismissed.
void CardsPush(const InfoCard& card);
bool CardsVisible();
void CardsDismiss();
void CardsFlip();  // older card, wraps
const InfoCard* CardsCurrent();
void CardsDraw();

void TickerSet(const std::string& chunk);
void TickerClear();
void TickerDraw(uint32_t t_ms);
