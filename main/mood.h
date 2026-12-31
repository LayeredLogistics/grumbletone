#pragma once

#include "face.h"

#include <string>

void MoodInit();
void MoodCheer();
void MoodCrank();
void MoodNoteBattery(int percent);
FaceMood MoodFace();
std::string MoodPrompt();
