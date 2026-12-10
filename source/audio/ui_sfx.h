#pragma once
// Menu sounds are disabled; this interface remains for existing callers.

enum UiSfx {
    SFX_CURSOR,   // d-pad / left stick step, L1 / R1
    SFX_DECIDE,   // Cross
    SFX_CANCEL,   // Circle
    SFX_OPTION,   // Triangle
    SFX_COUNT
};

// Load the sounds and open the port.  Call once, after plog is up.
void ui_sfx_init(void);

// Queue a sound.  Cheap, main-thread, and a no-op while suspended, disabled
// or before init -- so input code can call it unconditionally.
void ui_sfx_play(int sfx);

// Close / reopen the port around video playback.  Both are idempotent.
void ui_sfx_suspend(void);
void ui_sfx_resume(void);

// The Menu Sounds setting.  Off silences the effects at once; on loads them
// and opens the port if that never happened (they were off at launch).
// Saved, so it holds across launches.
bool ui_sfx_enabled(void);
void ui_sfx_set_enabled(bool on);
