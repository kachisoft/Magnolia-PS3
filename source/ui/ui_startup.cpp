#include <sysutil/sysutil.h>
#include <stdio.h>
#include <string.h>

#include "ui.h"
#include "velvet.h"
#include "ui_visuals.h"
#include "ui_wave.h"
#include "ui_card_gpu.h"
#include "ui_startup.h"
#include "ui_startup_feedback.h"
#include "ui_server_nav.h"
#include "plex_account.h"
#include "plex_discovery_worker.h"
#include "plex_pms_probe.h"
#include "ui_plex_library.h"
#include "plex_library_worker.h"
#include "stb_image.h"
#include "plex_network.h"
#include "magnolia_paths.h"
#include "magnolia_log.h"
#include "plex_settings.h"
#include "native_audio.h"
#include <lv2/systime.h>

extern void crash_log(const char *msg);

void ui_magnolia_art(int x,int y,int size,unsigned char opacity) {
    static u32 pixels[192*192];
    static int width=0,height=0;
    static bool attempted=false;
    if(!attempted) {
        attempted=true;
        int w=0,h=0,channels;
        const char path[]=MAGNOLIA_USRDIR "/magnolia-ui.png";
        if(stbi_info(path,&w,&h,&channels) && w>0 && h>0 && w<=192 && h<=192) {
            unsigned char *image=stbi_load(path,&w,&h,&channels,4);
            if(image && w>0 && h>0 && w<=192 && h<=192) {
                // Tint the cached UI copy once. Preserve the flower's alpha and shading.
                for(int i=0;i<w*h;++i) {
                    const auto *rgba=image+4*i;
                    const unsigned light=(rgba[0]+2*rgba[1]+rgba[2])/4;
                    const unsigned r=(7*rgba[0]+light*((Velvet::focus>>16)&255)/255)/8;
                    const unsigned g=(7*rgba[1]+light*((Velvet::focus>>8)&255)/255)/8;
                    const unsigned b=(7*rgba[2]+light*(Velvet::focus&255)/255)/8;
                    pixels[i]=(u32)rgba[3]<<24 | r<<16 | g<<8 | b;
                }
                width=w;
                height=h;
            }
            stbi_image_free(image);
        }
    }
    if(width) drawScaledArtwork(pixels,width,height,x,y,size*width/height,size,opacity);
}

static const char *account_message(int state) {
    switch (state) {
    case PLEX_ACCOUNT_STARTING: return "Checking saved Plex session...";
    case PLEX_ACCOUNT_IDLE: return "Get a code to link Magnolia to Plex.";
    case PLEX_ACCOUNT_REQUESTING: return "Requesting a secure authorization code...";
    case PLEX_ACCOUNT_WAITING: return "Waiting for authorization";
    case PLEX_ACCOUNT_RETRYING: return "Temporary connection issue. Retrying...";
    case PLEX_ACCOUNT_VERIFYING: return "Validating your Plex account...";
    case PLEX_ACCOUNT_CONNECTED: return "Successfully connected to Plex";
    case PLEX_ACCOUNT_EXPIRED: return "This code expired. Get a new code to continue.";
    case PLEX_ACCOUNT_CANCELLED: return "Sign-in cancelled.";
    case PLEX_ACCOUNT_CANCELLING: return "Cancelling sign-in...";
    case PLEX_ACCOUNT_NETWORK_ERROR: return "Magnolia couldn't reach Plex securely. Check your connection.";
    case PLEX_ACCOUNT_TIME_ERROR: return "Set the PS3 date and time, then retry.";
    case PLEX_ACCOUNT_STORAGE_ERROR: return "Magnolia couldn't access your saved sign-in on this PS3.";
    case PLEX_ACCOUNT_API_ERROR: return "Plex couldn't complete Magnolia's sign-in. Try again.";
    case PLEX_ACCOUNT_REAUTH_REQUIRED: return "Plex rejected this session. Please link your account again.";
    case PLEX_ACCOUNT_LOGGING_OUT: return "Removing the saved Plex session...";
    default: return "";
    }
}

static void startup_actions(u32 x,int y,const char *hint) {
    float size=UIS_TF(20);
    int available=(int)display_width-XMB_OX-(int)x-UIS_W(24);
    int width=ttf_rich_width(hint,size,false);
    if(width>available && available>0) size*=available/(float)width;
    drawTTF_rich(x,(u32)y,hint,size,Velvet::secondary,false);
}

static const char *storage_failure;

static void draw_account_screen(int state,bool exiting,bool storage_ok) {
    const u32 x = (u32)(XMB_OX + UIS_W(80));
    const int top = XMB_OY + UIS_H(72);
    drawTTF(x, (u32)top, "Magnolia for PS3", UIS_TF(40), Velvet::text, true);
    ui_magnolia_art((int)display_width-XMB_OX-UIS_W(210),top,UIS_H(100));
    drawTTF(x, (u32)(top + UIS_H(45)), "Unofficial Plex client  |  " MAGNOLIA_VERSION,
            UIS_TF(15), Velvet::secondary);
    if(!storage_ok && !exiting) {
        drawTTF(x,(u32)(top+UIS_H(112)),"Magnolia couldn't prepare its saved data.",UIS_TF(19),Velvet::text);
        char folder[96];
        snprintf(folder,sizeof folder,"Check access to data%s",storage_failure+sizeof(MAGNOLIA_ROOT)-1);
        drawTTF_clipped(x,(u32)(top+UIS_H(148)),folder,UIS_TF(16),Velvet::secondary,
                       uis_safe_w()-UIS_W(160),UI_FACE_REGULAR);
        startup_actions(x,top+UIS_H(465),"{X} Retry   {O} Exit");
        return;
    }
    if (state != PLEX_ACCOUNT_CONNECTED) {
        drawTTF(x, (u32)(top + UIS_H(78)), "Connect your Plex account", UIS_TF(22), Velvet::text, true);
        drawTTF_clipped(x, (u32)(top + UIS_H(112)), exiting?"Closing Magnolia...":account_message(state),
                        UIS_TF(19), Velvet::secondary, uis_safe_w()-UIS_W(160), UI_FACE_REGULAR);
    } else {
        drawTTF(x, (u32)(top + UIS_H(78)), account_message(state), UIS_TF(20), Velvet::text, true);
    }
    if (state == PLEX_ACCOUNT_WAITING ||
        (state == PLEX_ACCOUNT_RETRYING && plex_account_has_authorization())) {
        drawTTF(x, (u32)(top + UIS_H(150)), "Visit plex.tv/link", UIS_TF(24), Velvet::lavender, true);
        drawTTF(x, (u32)(top + UIS_H(204)), "Enter this code", UIS_TF(18), Velvet::text);
        drawTTF(x, (u32)(top + UIS_H(240)), plex_account_code(), UIS_TF(58), Velvet::focus, true);
    }
    const char *hint=nullptr;
    if (state==PLEX_ACCOUNT_CONNECTED) hint="{X} Servers   {O} Exit   {TRIANGLE} Sign out";
    else if (ui_startup_can_retry(state)) hint="{X} Retry   {O} Exit";
    else if (!plex_account_busy()) hint="{X} Get code   {O} Exit";
    else if (plex_account_cancelable() && state!=PLEX_ACCOUNT_LOGGING_OUT) hint="{O} Cancel";
    if(hint) startup_actions(x,top+UIS_H(465),hint);
}

static const char *server_status(const PlexDiscoveryItem &item) {
    if(item.online) return "Online";
    if(item.failure==PLEX_DISC_IO_AUTH) return "No server access";
    if(!item.attempts && item.failure==PLEX_DISC_IO_OK) return "Choose to connect";
    switch(item.failure) {
    case PLEX_DISC_IO_UNSUPPORTED: return "Unsupported route";
    case PLEX_DISC_IO_SETUP: return "Setup failed";
    case PLEX_DISC_IO_TLS: return "TLS failed";
    case PLEX_DISC_IO_TIMEOUT: return "Timed out";
    case PLEX_DISC_IO_HTTP: return "HTTP error";
    case PLEX_DISC_IO_IDENTITY: return "Identity failed";
    case PLEX_DISC_IO_TOO_LARGE: return "Response too large";
    default: return "Unreachable";
    }
}
static int server_first_row(int selected) { return selected>4?selected-4:0; }

static int server_row_y(int row) { return XMB_OY+UIS_H(210+row*42); }

static void draw_server_surfaces(const PlexDiscoverySnapshot &servers,int selected,
                                 bool exiting,bool library_busy) {
    if(exiting || library_busy) return;
    const int first=server_first_row(selected);
    for(int row=0; row<6 && first+row<(int)servers.count; ++row)
        velvet_panel_gpu(XMB_OX+UIS_W(64),server_row_y(row)-UIS_H(6),
                         uis_safe_w()-UIS_W(128),UIS_H(37),UIS_H(7),first+row==selected);
}

static void draw_server_screen(const PlexDiscoverySnapshot *s, int selected, bool exiting, bool library_busy, bool connecting) {
    const u32 x=(u32)(XMB_OX+UIS_W(80)); const int top=XMB_OY+UIS_H(72);
    drawTTF(x,(u32)top,"Magnolia for PS3",UIS_TF(40),Velvet::text,true);
    drawTTF(x,(u32)(top+UIS_H(60)),"Select a Plex server",UIS_TF(24),Velvet::text,true);
    if(exiting) drawTTF(x,(u32)(top+UIS_H(110)),"Finishing background requests...",UIS_TF(18),Velvet::text);
    else if(library_busy) drawTTF(x,(u32)(top+UIS_H(110)),"Finishing library request...",UIS_TF(18),Velvet::text);
    else if(s->state==PLEX_DISCOVERY_RUNNING) drawTTF(x,(u32)(top+UIS_H(110)),
        connecting?"Connecting to selected server...":"Finding servers...",UIS_TF(20),Velvet::text);
    else if(s->state==PLEX_DISCOVERY_CANCELLING) drawTTF(x,(u32)(top+UIS_H(110)),"Cancelling request...",UIS_TF(20),Velvet::text);
    else if(s->state==PLEX_DISCOVERY_ERROR) {
        drawTTF(x,(u32)(top+UIS_H(110)),"Magnolia couldn't refresh your Plex servers.",UIS_TF(18),Velvet::text);
    }
    else if(s->state==PLEX_DISCOVERY_CANCELLED) drawTTF(x,(u32)(top+UIS_H(110)),"Server search cancelled.",UIS_TF(18),Velvet::text);
    else if(s->state==PLEX_DISCOVERY_READY && !s->count) drawTTF(x,(u32)(top+UIS_H(110)),"No Plex servers found.",UIS_TF(20),Velvet::text);
    const int first=server_first_row(selected);
    const int status_x=XMB_OX+uis_safe_w()*70/100;
    for(int row=0; !exiting && !library_busy && row<6 && first+row<(int)s->count; ++row) {
        const int i=first+row, y=server_row_y(row);
        const bool active=i==selected;
        if(active) drawRect(XMB_OX+UIS_W(68),y,UIS_W(5)>1?UIS_W(5):2,UIS_H(23),Velvet::focus);
        drawTTF_clipped(x,(u32)y,s->items[i].name,UIS_TF(20),
                        active?Velvet::focus:Velvet::text,status_x-(int)x-UIS_W(16),UI_FACE_BOLD);
        drawTTF_clipped(status_x,(u32)y,server_status(s->items[i]),UIS_TF(18),Velvet::secondary,
                        XMB_OX+uis_safe_w()-status_x-UIS_W(80),UI_FACE_REGULAR);
    }
    if(exiting || s->state==PLEX_DISCOVERY_CANCELLING) return;
    if(library_busy) { startup_actions(x,top+UIS_H(450),"{O} Back"); return; }
    if(s->state==PLEX_DISCOVERY_RUNNING) startup_actions(x,top+UIS_H(450),"{O} Cancel");
    else if(s->state==PLEX_DISCOVERY_READY && selected>=0 && selected<(int)s->count) {
        startup_actions(x,top+UIS_H(420),"{DPAD_UD} Move   {X} Connect / Retry");
        startup_actions(x,top+UIS_H(450),"{SQUARE} Refresh   {O} Back");
    } else {
        if(s->count) startup_actions(x,top+UIS_H(420),"{DPAD_UD} Move");
        startup_actions(x,top+UIS_H(450),"{X} Refresh   {O} Back");
    }
}

static bool prepare_saved_data() {
    const bool ok=magnolia_storage_prepare(MAGNOLIA_ROOT,&storage_failure);
    magnolia_event(MAG_STORAGE,ok);
    if(ok) {
        magnolia_log_start();
        native_audio_recover();
        plex_settings_load();
        if(plex_settings.safe_area_steps>=0)
            overscan_set_frac(plex_settings.safe_area_steps*OVERSCAN_STEP_FRAC);
        magnolia_event(MAG_SETTINGS,plex_settings.bitstream,plex_settings.safe_area_steps,
            plex_settings.subtitle_language);
        wave_init();
        ui_card_gpu_init();
    }
    return ok;
}

void ui_startup_run(void) {
    running = 1;
    init_btns();
    crash_log("startup: Plex account screen entered");
    bool storage_ok=prepare_saved_data();
    if(storage_ok) plex_account_startup();

    bool presented = false, exiting = false, server_screen = false, auto_discovered = false, preference_applied = false;
    bool signout_pending=false;
    int server_selected=0, connecting=-1; static PlexDiscoverySnapshot servers;
    unsigned frames=0, worst_us=0, worst_tick_us=0;
    s64 sample_at=sysGetSystemTime();
    for (;;) {
        s64 frame_at=sysGetSystemTime();
        magnolia_log_flush();
        sysUtilCheckCallback();
        if (!running && !exiting) {
            exiting = true;
            magnolia_event(MAG_CLOSE,1);
            plex_account_cancel();
            plex_discovery_cancel();
            ui_plex_library_close();
            magnolia_log_flush(true);
        }
        if (running) poll_buttons();
        int state = plex_account_state();
        if(state==PLEX_ACCOUNT_CONNECTED && !auto_discovered && !exiting) {
            auto_discovered=true; server_screen=true; preference_applied=false; plex_discovery_start();
        }
        if(state!=PLEX_ACCOUNT_CONNECTED) auto_discovered=false;
        bool browsing=ui_plex_library_visible();
        ui_plex_library_tick(running && !exiting);
        const auto library_exit=ui_plex_library_take_exit();
        if(library_exit==PlexLibraryExit::ChangeServer) server_screen=true;
        if(library_exit==PlexLibraryExit::SignOut) signout_pending=true;
        if(signout_pending && !exiting && !ui_plex_library_busy() && plex_discovery_stop()) {
            signout_pending=false;
            server_screen=false;
            plex_account_logout();
        }
        if(ui_plex_library_take_player_return()) {
            // The player owned flips while the shell was suspended. Begin a
            // new shell frame instead of waiting for its old flip status.
            rsxSync();
            gcmResetFlipStatus();
            presented=false;
            sample_at=frame_at=sysGetSystemTime();
            frames=worst_us=worst_tick_us=0;
        }
        const bool handled_server=server_screen;
        if(running && !exiting && server_screen && !browsing && !signout_pending && ui_plex_library_busy() && BTN_PRESSED(circle))
            server_screen=false;
        if(running && !exiting && server_screen && !browsing && !signout_pending && !ui_plex_library_busy()) {
            plex_discovery_snapshot(&servers);
            if(connecting>=0 && servers.state==PLEX_DISCOVERY_READY) {
                if(plex_discovery_select((size_t)connecting)) ui_plex_library_open();
                connecting=-1;
                if(ui_plex_library_visible()) continue;
            }
            if(servers.state==PLEX_DISCOVERY_READY && !preference_applied) {
                preference_applied=true; const char *preferred=plex_discovery_preferred();
                for(size_t i=0;i<servers.count;i++) if(!strcmp(preferred,servers.items[i].identifier)) server_selected=(int)i;
            }
            if(running && BTN_PRESSED(up)) server_selected=ui_server_focus(server_selected,(int)servers.count,-1);
            if(running && BTN_PRESSED(down)) server_selected=ui_server_focus(server_selected,(int)servers.count,1);
            const bool can_select=servers.state==PLEX_DISCOVERY_READY && server_selected>=0 &&
                server_selected<(int)servers.count;
            const bool searching=servers.state==PLEX_DISCOVERY_RUNNING;
            const bool busy=searching || servers.state==PLEX_DISCOVERY_CANCELLING;
            auto action=ui_startup_action(BTN_PRESSED(cross),BTN_PRESSED(circle),busy,searching);
            if(action==StartupAction::Cancel) { connecting=-1; plex_discovery_cancel(); }
            else if(action==StartupAction::Back) server_screen=false;
            else if(action==StartupAction::PressCross && can_select) {
                if(plex_discovery_connect_selected((size_t)server_selected)) connecting=server_selected;
            } else if(action==StartupAction::PressCross ||
                      (action==StartupAction::None && !busy && BTN_PRESSED(square))) {
                server_selected=0;
                preference_applied=false;
                plex_discovery_refresh();
            }
        }
        if(running && !handled_server && !server_screen && !browsing && !exiting && !signout_pending) {
            const auto action=ui_startup_action(BTN_PRESSED(cross),BTN_PRESSED(circle),
                plex_account_busy(),plex_account_cancelable() && state!=PLEX_ACCOUNT_LOGGING_OUT);
            if(action==StartupAction::Back) {
                crash_log("startup: exit selected");
                exiting=true;
                magnolia_event(MAG_CLOSE,1);
                plex_discovery_cancel();
                magnolia_log_flush(true);
            } else if(action==StartupAction::Cancel) plex_account_cancel();
            else if(action==StartupAction::PressCross) {
                if(!storage_ok) {
                    storage_ok=prepare_saved_data();
                    if(storage_ok) plex_account_startup();
                } else if(state==PLEX_ACCOUNT_CONNECTED) { server_screen=true; preference_applied=false; plex_discovery_start(); }
                else if(ui_startup_can_retry(state)) plex_account_retry();
                else plex_account_link();
            } else if(state==PLEX_ACCOUNT_CONNECTED && BTN_PRESSED(triangle)) {
                if(plex_discovery_stop()) plex_account_logout();
            }
        }
        if (exiting && !ui_plex_library_busy() && !plex_artwork_active() &&
            !plex_account_busy() && plex_discovery_stop()) break;
        const unsigned tick_us=(unsigned)(sysGetSystemTime()-frame_at);
        if(tick_us>worst_tick_us) worst_tick_us=tick_us;
        const bool flip_ready=!presented || waitflip_timeout(250000);
        ui_plex_library_present_artwork(flip_ready);
        if(flip_ready) {
            const bool library_visible=ui_plex_library_visible();
            const bool video_loading=library_visible && ui_plex_library_video_loading();
            clearScreen(video_loading?0:XMB_BG);
            if(storage_ok && !video_loading) wave_draw();
            const bool library_busy=server_screen && ui_plex_library_busy();
            if(library_visible) ui_plex_library_gpu();
            else if(server_screen) {
                plex_discovery_snapshot(&servers);
                if(servers.state==PLEX_DISCOVERY_READY)
                    server_selected=ui_server_focus(server_selected,(int)servers.count,0);
                draw_server_surfaces(servers,server_selected,exiting,library_busy);
            } else if(storage_ok) {
                velvet_panel_gpu(XMB_OX+UIS_W(64),XMB_OY+UIS_H(132),
                                 uis_safe_w()-UIS_W(128),UIS_H(312),UIS_H(10));
            }
            rsxSync();
            state = plex_account_state();
            if(library_visible) ui_plex_library_draw();
            else if(server_screen)
                draw_server_screen(&servers,server_selected,exiting,library_busy,connecting>=0);
            else draw_account_screen(state,exiting,storage_ok);
            flip();
            presented = true;
            ++frames;
        }
        const s64 now=sysGetSystemTime();
        const unsigned frame_us=(unsigned)(now-frame_at);
        if(frame_us>worst_us) worst_us=frame_us;
        if(now-sample_at>=5000000) {
            if(browsing) magnolia_event(MAG_UI_FRAME,(int)(frames*1000000ULL/(now-sample_at)),worst_us/1000,worst_tick_us/1000);
            sample_at=now;
            frames=worst_us=worst_tick_us=0;
        }
    }
    plex_account_stop();
    magnolia_event(MAG_CLOSE,2);
    magnolia_log_flush(true);
    plex_network_shutdown();
    magnolia_event(MAG_NETWORK_STOP);
    magnolia_log_flush(true);
    crash_log("startup: Plex account screen leaving");
}
