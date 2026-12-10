// Optional firmware sounds disabled in Magnolia (2026-11-23).
#include "ui_sfx.h"
void ui_sfx_init(void) {}
void ui_sfx_play(int) {}
void ui_sfx_suspend(void) {}
void ui_sfx_resume(void) {}
bool ui_sfx_enabled(void) { return false; }
void ui_sfx_set_enabled(bool) {}
