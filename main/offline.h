#pragma once

#include <string>

void OfflineInit();
bool OfflineActive();
void OfflineOpen();
void OfflineClose();
void OfflineLeftTap();
void OfflineRightTap();
void OfflineDraw();

// Notes queued while offline. The next online session reads and clears them.
std::string OfflineNotesSummary();
void OfflineClearNotes();
