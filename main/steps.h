#pragma once

#include <string>
#include <vector>

std::string StepsStart(const std::string& title, const std::vector<std::string>& steps);
std::string StepsNext();
std::string StepsPrev();
bool StepsActive();
void StepsStop();
void StepsShow();
