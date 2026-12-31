#pragma once

#include <string>

void PartsInit();
std::string PartsAdd(const std::string& name, int qty, const std::string& note);
std::string PartsRemove(const std::string& name, int qty);
std::string PartsFind(const std::string& query);
std::string PartsTodayText();
