#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>

#include <ppu-types.h>
#include <sys/process.h>
#include <sysutil/sysutil.h>
#include <rsx/rsx.h>
#include <io/pad.h>

#include "rsxutil.h"
#include "ui.h"
#include "ui_visuals.h"
#include "meminfo.h"
#include "magnolia_log.h"
#include "lclog.h"
#include "ui_startup.h"

SYS_PROCESS_PARAM(1001, 0x8000000);

// Defined here; declared extern in ui.h so all other modules can read it.
u32 running = 0;
// Non-zero while the system draws over the app (PS button menu, dialogs).
// The system only renders that overlay on the app's own flips, so any loop
// that idles without flipping must keep flipping while this is set.
volatile u32 g_sys_overlay = 0;

// -------------------------------------------------------
// System callbacks
// -------------------------------------------------------

extern "C" {
static void program_exit_callback(void) {
    sysUtilUnregisterCallback(SYSUTIL_EVENT_SLOT0);
    gcmSetWaitFlip(context);
    rsxFinish(context, 1);
}
static void sysutil_exit_callback(u64 status, u64 param, void *usrdata) {
    (void)usrdata;
    // Every event, not just EXIT_GAME: an XMB open/close or menu event during
    // the 24p confirmation window must be visible in the lifecycle trace.
    lc_logf("sysutil: event status=0x%llx param=0x%llx",
            (unsigned long long)status, (unsigned long long)param);
    if (status == SYSUTIL_EXIT_GAME) running = 0;
    if (status == SYSUTIL_DRAW_BEGIN) g_sys_overlay = 1;
    if (status == SYSUTIL_DRAW_END)   g_sys_overlay = 0;
}
}

// -------------------------------------------------------
// Numeric player and boot breadcrumbs avoid recording media or credentials.
void crash_log(const char *msg) {
    if(!msg) return;
    const bool player=msg[0]=='p';
    const char *number=msg+(player?1:0);
    if(*number>='0' && *number<='9')
        magnolia_event(MAG_PLAYER_STAGE,(int)strtol(number,NULL,10),player,(int)meminfo_avail_kb());
}

// -------------------------------------------------------
// Entry point
// -------------------------------------------------------

int main(int argc, const char *argv[]) {
    (void)argc; (void)argv;

    magnolia_event(MAG_START);

    crash_log("1 memalign");
    void *host_addr = memalign(1024*1024, HOST_SIZE);
    crash_log(host_addr ? "1b host_addr ok" : "1b host_addr NULL");

    crash_log("2 init_screen");
    init_screen(host_addr, HOST_SIZE);

    crash_log("3 ioPadInit");
    ioPadInit(7);
    input_init();

    crash_log("4 atexit");
    atexit(program_exit_callback);

    crash_log("5 sysutil_cb");
    sysUtilRegisterCallback(0, sysutil_exit_callback, NULL);

    crash_log("6 ui_init");
    ui_init();
    ps_sprites_preload();
    ui_startup_run();
    rsxSync();
    ui_cleanup();
    magnolia_event(MAG_CLOSE,3);
    magnolia_log_stop();
    magnolia_log_flush(true);
    return 0;
}
