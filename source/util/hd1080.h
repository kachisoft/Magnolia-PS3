#pragma once
#include <ppu-types.h>

// -------------------------------------------------------------------------
//  1080p playback (Alpha) toggle
// -------------------------------------------------------------------------
//  Experimental switch for requesting a full 1920x1080 High-profile transcode
//  instead of the default 1280x720 path.
//
//  Persisted as "0"/"1" in the app data dir next to the other settings files.

void hd1080_load(void);            // read the persisted value (once, at startup)
void hd1080_save(void);            // persist the current value
bool hd1080_enabled(void);         // true => request the 1080p High-profile path
void hd1080_set_enabled(bool on);  // set + persist immediately
