#include "steps.h"

#include "cards.h"

#include <cstdio>
#include <mutex>

namespace {

std::mutex g_mu;
std::string g_title;
std::vector<std::string> g_steps;
int g_index = -1;

void ShowLocked() {
    if (g_index < 0 || g_index >= static_cast<int>(g_steps.size())) {
        return;
    }
    InfoCard card;
    card.title = g_title.empty() ? "STEPS" : g_title;
    char buf[16];
    int step_no = g_index + 1;
    int step_count = static_cast<int>(g_steps.size());
    if (step_no < 0) step_no = 0;
    if (step_no > 99) step_no = 99;
    if (step_count < 0) step_count = 0;
    if (step_count > 99) step_count = 99;
    snprintf(buf, sizeof(buf), "%d/%d", step_no, step_count);
    card.value = buf;
    card.detail = g_steps[g_index];
    card.lines.push_back("L NEXT  HOLD BACK");
    CardsPush(card);
}

}  // namespace

std::string StepsStart(const std::string& title, const std::vector<std::string>& steps) {
    if (steps.empty()) {
        return "{\"error\":\"no steps\"}";
    }
    std::lock_guard<std::mutex> lock(g_mu);
    g_title = title.empty() ? "STEPS" : title;
    if (g_title.size() > 16) {
        g_title.resize(16);
    }
    g_steps.clear();
    for (const auto& step : steps) {
        if (g_steps.size() >= 12) {
            break;
        }
        std::string s = step;
        if (s.size() > 48) {
            s.resize(48);
        }
        if (!s.empty()) {
            g_steps.push_back(s);
        }
    }
    if (g_steps.empty()) {
        g_index = -1;
        return "{\"error\":\"no steps\"}";
    }
    g_index = 0;
    ShowLocked();
    return "{\"ok\":true}";
}

std::string StepsNext() {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_index < 0) {
        return "{\"error\":\"no walkthrough\"}";
    }
    if (g_index + 1 < static_cast<int>(g_steps.size())) {
        g_index++;
    }
    ShowLocked();
    return "{\"ok\":true}";
}

std::string StepsPrev() {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_index < 0) {
        return "{\"error\":\"no walkthrough\"}";
    }
    if (g_index > 0) {
        g_index--;
    }
    ShowLocked();
    return "{\"ok\":true}";
}

bool StepsActive() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_index >= 0;
}

void StepsStop() {
    std::lock_guard<std::mutex> lock(g_mu);
    g_index = -1;
    g_steps.clear();
}

void StepsShow() {
    std::lock_guard<std::mutex> lock(g_mu);
    ShowLocked();
}
