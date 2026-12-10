#include "plex_identity_store.h"
#include "magnolia_paths.h"
#include <lv2/system.h>
#include <sys/file.h>

static int ps3_random(void *context, uint8_t *out, size_t size) {
    (void)context;
    if (size > RANDOM_NUMBER_MAX_SIZE) return -1;
    return sysGetRandomNumber(out, (u64)size) == 0 ? 0 : -1;
}
int plex_identity_ps3_load_or_create(PlexIdentity *id) {
    /* This namespace is independent of the installed Jellyfin title. */
    const char *dir = MAGNOLIA_AUTH;
    sysLv2FsMkdir(dir,0700); /* May already exist; opening the file decides. */
    return plex_identity_load_or_create(MAGNOLIA_AUTH "/device.key", id, ps3_random, NULL);
}
