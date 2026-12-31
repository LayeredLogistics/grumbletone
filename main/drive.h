#pragma once

#include "settings_store.h"

#include <string>

void DriveInit(const DeviceSettings& settings);
void DriveSetClient(const std::string& client_id, const std::string& client_secret);
void DriveStartLink();
void DriveCancelLinkUi();
void DriveRequestSync();
bool DriveLinkActive();
std::string DriveUserCode();
std::string DriveVerifyUrl();
std::string DriveStatusLine();
std::string DriveTakeNotice();
std::string DriveWriteBug(const std::string& topic, const std::string& error_text);
std::string DriveWriteOutbox(const std::string& project, const std::string& done,
                             const std::string& next, const std::string& check);
std::string DriveTellAssistant(const std::string& topic, const std::string& message);
void DrivePollInbox();
