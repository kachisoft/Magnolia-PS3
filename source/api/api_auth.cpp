#include "jellyfin_api.h"

// Shared inherited transport still uses this default device id.
const char *jf_device_id(void) { return "ps3"; }
volatile bool g_auth_expired = false;
