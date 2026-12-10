// App-data directory helper — see jf_paths.h.

#include "magnolia_paths.h"
#include "jf_paths.h"

#include <stdio.h>

const char *jf_data_path(const char *name) {
    static char buf[128];
    snprintf(buf, sizeof(buf), "%s/%s", MAGNOLIA_SETTINGS, name);
    return buf;
}
