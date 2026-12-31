#pragma once

#include <string>

void OtaInit();
void OtaSetUrl(const std::string& url);
void OtaRequest();
bool OtaBusy();
std::string OtaStatus();
void OtaMarkValid();
