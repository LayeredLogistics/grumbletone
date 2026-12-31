#pragma once

#include "settings_store.h"

enum class UiMode {
    kFace,
    kCard,
    kMenu,
    kVolume,
    kLock,
    kHandoff,
};

void MenuOpen();
void MenuClose();
bool MenuIsOpen();
void MenuMove();     // left tap
void MenuActivate(); // right tap
void MenuDraw();
const char* MenuSelectedName();

// Returns true if the menu consumed the action and the caller should not talk.
bool MenuVolumeStep(int delta);
int MenuSelected();
