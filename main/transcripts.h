#pragma once

#include <string>

void TranscriptsInit();
void TranscriptAdd(const char* who, const std::string& text);
void TranscriptFlush();
std::string TranscriptRecent();
