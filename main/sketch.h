#pragma once

#include <string>

// Compact 128x128 sketch. ParseSketch validates and clamps the tool JSON.
// On failure, error is a short reason and the returned string is empty.
std::string ParseSketch(const std::string& args_json, std::string& error);

// Draws a previously validated sketch. Safe to call with an empty string.
void DrawSketch(const std::string& sketch_json);
