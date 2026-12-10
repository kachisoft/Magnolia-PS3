#include "statsovl.h"

static bool visible;

bool statsovl_shown() { return visible; }
void statsovl_toggle_shown() { visible=!visible; }
void statsovl_session_begin(bool shown) { visible=shown; }
void statsovl_session_end() { visible=false; }
