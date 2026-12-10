#pragma once

#include "plex_account.h"

enum class StartupAction { None, PressCross, Cancel, Back };

static inline StartupAction ui_startup_action(bool cross,bool circle,bool busy,bool cancelable) {
    if(circle) return busy?(cancelable?StartupAction::Cancel:StartupAction::None):StartupAction::Back;
    return cross && !busy?StartupAction::PressCross:StartupAction::None;
}

static inline bool ui_startup_can_retry(int state) {
    return state==PLEX_ACCOUNT_NETWORK_ERROR || state==PLEX_ACCOUNT_TIME_ERROR ||
           state==PLEX_ACCOUNT_STORAGE_ERROR || state==PLEX_ACCOUNT_API_ERROR;
}
