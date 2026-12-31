#pragma once

#include <string>
#include <vector>

struct BenchTimer {
    std::string label;
    int remaining_s = 0;
};

void TimersInit();
void TimersPoll();
std::string TimersSet(const std::string& label, int seconds);
std::vector<BenchTimer> TimersList();
std::string TimersListText();

bool TimersAlarmActive();
std::string TimersAlarmLabel();
void TimersDismissAlarm();
bool TimersTakeChime();
bool TimersTakeAnnounce(std::string& label);
