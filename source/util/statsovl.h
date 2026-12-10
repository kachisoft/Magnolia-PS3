#pragma once

// Session-only visibility. The persisted default lives in PlexSettings.
bool statsovl_shown();
void statsovl_toggle_shown();
void statsovl_session_begin(bool shown);
void statsovl_session_end();
