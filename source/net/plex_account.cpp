#include "plex_account.h"
#include "plex_account_lifecycle.h"

#include "http.h"
#include "plex_https.h"
#include "plex_network.h"
#include "magnolia_log.h"
#include "magnolia_paths.h"
#include "plex_pin_transport.h"
#include "plex_refresh_flow.h"
#include "plex_token_validation.h"
#include "plex_token_ps3.h"
#include "plex_identity_store.h"
#include "plex_auth_model.h"
#include "plex_auth_json.h"
#include "plex_auth_protocol.h"
#include "plex_pin_flow.h"
#include "timing.h"
#include "monocypher.h"

#include <lv2/system.h>
#include <sys/thread.h>
#include <sys/systime.h>
#include <unistd.h>
#include <string.h>

static const char kCaFile[] = MAGNOLIA_CA_FILE;
static PlexAccountLifecycle s_lifecycle = PLEX_ACCOUNT_LIFECYCLE_INITIALIZER;
static unsigned int s_worker_generation = 0;
static sys_ppu_thread_t s_thread;
static bool s_started = false;
static int s_last_job = 0;
static char s_auth_url[512];
static char s_code[65];

enum { JOB_STARTUP = 1, JOB_LINK, JOB_LOGOUT };
enum { TOKEN_TRIES = 3 };

static void publish(int state) {
    if(state!=plex_account_lifecycle_result(&s_lifecycle))
        magnolia_event(MAG_AUTH,state,plex_account_diagnostic_stage(),plex_account_diagnostic_code());
    plex_account_lifecycle_state(&s_lifecycle, s_worker_generation, state);
}

static void set_stage(int stage, int diagnostic_code) {
    plex_account_lifecycle_stage(&s_lifecycle, s_worker_generation, stage, diagnostic_code);
}

int plex_account_state(void) {
    return __atomic_load_n(&s_lifecycle.state, __ATOMIC_ACQUIRE);
}

int plex_account_busy(void) {
    return plex_account_lifecycle_busy_state(plex_account_state());
}

int plex_account_cancelable(void) {
    return plex_account_lifecycle_cancelable(&s_lifecycle);
}

int plex_account_diagnostic_stage(void) {
    return __atomic_load_n(&s_lifecycle.stage, __ATOMIC_ACQUIRE);
}

int plex_account_diagnostic_code(void) {
    return __atomic_load_n(&s_lifecycle.diagnostic_code, __ATOMIC_ACQUIRE);
}

int plex_account_thread_create_result(void) {
    return __atomic_load_n(&s_lifecycle.thread_create_result, __ATOMIC_ACQUIRE);
}

int plex_account_cancel_acknowledged(void) {
    return __atomic_load_n(&s_lifecycle.cancel_acknowledged, __ATOMIC_ACQUIRE);
}

const char *plex_account_authorization_url(void) { return s_auth_url; }
const char *plex_account_code(void) { return s_code; }
int plex_account_has_authorization(void) { return s_auth_url[0] != 0; }

static int cancelled(void) {
    return plex_account_lifecycle_cancelled(&s_lifecycle);
}

static int unix_time(uint64_t *seconds) {
    u64 sec = 0, nsec = 0;
    if (sysGetCurrentTime(&sec, &nsec) != 0 || sec < 1577836800ULL || sec > 4102444800ULL)
        return 0;
    *seconds = (uint64_t)sec;
    return 1;
}

static uint64_t monotonic_ms(void) {
    return timing_get_us() / 1000ULL;
}

static int network_start(void) {
    set_stage(PLEX_ACCOUNT_STAGE_NETWORK_INIT, PLEX_ACCOUNT_DIAG_NONE);
#ifdef __PPU__
    if(!plex_network_ready()) {
        set_stage(PLEX_ACCOUNT_STAGE_NETWORK_INIT,PLEX_ACCOUNT_DIAG_NETWORK_INIT);
        return 0;
    }
    return !cancelled();
#else
    if (http_init() != HTTP_SUCCESS) {
        set_stage(PLEX_ACCOUNT_STAGE_NETWORK_INIT, PLEX_ACCOUNT_DIAG_NETWORK_INIT);
        return 0;
    }
    if (cancelled()) { http_end(); return 0; }
    set_stage(PLEX_ACCOUNT_STAGE_TLS_INIT, PLEX_ACCOUNT_DIAG_NONE);
    if (!plex_https_init()) {
        http_end();
        set_stage(PLEX_ACCOUNT_STAGE_TLS_INIT, PLEX_ACCOUNT_DIAG_TLS_INIT);
        return 0;
    }
    if (cancelled()) { plex_https_cleanup(); http_end(); return 0; }
    return 1;
#endif
}

static void network_end(void) {
#ifndef __PPU__
    plex_https_cleanup();
    http_end();
#endif
}

static void pause_for_retry(void) {
    for (int i = 0; i < 10 && !cancelled(); ++i) usleep(100000);
}

static PlexTokenStatus validate_with_retries(PlexPinTransport *t,
                                              const char *client_id,
                                              const char *token) {
    PlexTokenStatus result = PLEX_TOKEN_RETRY;
    for (int i = 0; i < TOKEN_TRIES; ++i) {
        if (cancelled()) return PLEX_TOKEN_CANCELLED;
        set_stage(PLEX_ACCOUNT_STAGE_SESSION_VALIDATION, PLEX_ACCOUNT_DIAG_NONE);
        publish(PLEX_ACCOUNT_VERIFYING);
        result = plex_token_validate(t, client_id, token);
        if (result != PLEX_TOKEN_RETRY) return result;
        if (i + 1 == TOKEN_TRIES) {
            set_stage(PLEX_ACCOUNT_STAGE_SESSION_VALIDATION, PLEX_ACCOUNT_DIAG_NETWORK_REQUEST);
            return result;
        }
        publish(PLEX_ACCOUNT_RETRYING);
        pause_for_retry();
    }
    return result;
}

static int save_validated_token(const char *client_id, const char *token) {
    set_stage(PLEX_ACCOUNT_STAGE_TOKEN_SAVE, PLEX_ACCOUNT_DIAG_NONE);
    if (!plex_token_ps3_save(client_id, token)) {
        set_stage(PLEX_ACCOUNT_STAGE_TOKEN_SAVE, PLEX_ACCOUNT_DIAG_TOKEN_SAVE);
        publish(PLEX_ACCOUNT_STORAGE_ERROR);
        return 0;
    }
    memset(s_auth_url, 0, sizeof s_auth_url);
    memset(s_code, 0, sizeof s_code);
    publish(PLEX_ACCOUNT_CONNECTED);
    return 1;
}

static int refresh_saved_token(const PlexIdentity *identity, PlexPinTransport *t,
                               uint64_t now) {
    char token[PLEX_TOKEN_CAP];
    memset(token, 0, sizeof token);
    set_stage(PLEX_ACCOUNT_STAGE_TOKEN_REFRESH, PLEX_ACCOUNT_DIAG_NONE);
    PlexRefreshResult rr = plex_refresh_run(identity, now, plex_pin_https_request, t,
                                            token, sizeof token);
    if (rr == PLEX_REFRESH_CANCELLED || cancelled()) {
        crypto_wipe(token, sizeof token);
        return 0;
    }
    if (rr == PLEX_REFRESH_CLOCK_ERROR) {
        set_stage(PLEX_ACCOUNT_STAGE_SYSTEM_CLOCK, PLEX_ACCOUNT_DIAG_SYSTEM_CLOCK);
        publish(PLEX_ACCOUNT_TIME_ERROR);
        crypto_wipe(token, sizeof token);
        return 0;
    }
    if (rr != PLEX_REFRESH_OK) {
        set_stage(PLEX_ACCOUNT_STAGE_TOKEN_REFRESH,
                  rr == PLEX_REFRESH_NETWORK_ERROR ? PLEX_ACCOUNT_DIAG_NETWORK_REQUEST :
                                                     PLEX_ACCOUNT_DIAG_REFRESH);
        publish(rr == PLEX_REFRESH_NETWORK_ERROR ? PLEX_ACCOUNT_NETWORK_ERROR : PLEX_ACCOUNT_API_ERROR);
        crypto_wipe(token, sizeof token);
        return 0;
    }
    PlexTokenStatus valid = validate_with_retries(t, identity->client_id, token);
    if (valid == PLEX_TOKEN_VALID) {
        int saved = save_validated_token(identity->client_id, token);
        crypto_wipe(token, sizeof token);
        return saved;
    }
    if (valid == PLEX_TOKEN_INVALID) {
        if (!plex_token_ps3_remove()) {
            set_stage(PLEX_ACCOUNT_STAGE_TOKEN_STORAGE, PLEX_ACCOUNT_DIAG_TOKEN_STORAGE);
            publish(PLEX_ACCOUNT_STORAGE_ERROR);
        }
        else publish(PLEX_ACCOUNT_REAUTH_REQUIRED);
    } else if (valid == PLEX_TOKEN_RETRY) publish(PLEX_ACCOUNT_NETWORK_ERROR);
    crypto_wipe(token, sizeof token);
    return 0;
}

/* Returns zero only for first launch, which should enter the PIN flow. */
static int restore_session(const PlexIdentity *identity, char *stored_token,
                           PlexPinTransport *t) {
    uint64_t now = 0;
    set_stage(PLEX_ACCOUNT_STAGE_TOKEN_STORAGE, PLEX_ACCOUNT_DIAG_NONE);
    enum PlexTokenLoadStatus token_status = plex_token_ps3_load_status(
        identity->client_id, stored_token, PLEX_TOKEN_CAP);
    if (token_status == PLEX_TOKEN_LOAD_MISSING) {
        set_stage(PLEX_ACCOUNT_STAGE_NO_SAVED_TOKEN, PLEX_ACCOUNT_DIAG_NONE);
        return 0;
    }
    if (token_status != PLEX_TOKEN_LOAD_VALID) {
        set_stage(PLEX_ACCOUNT_STAGE_TOKEN_STORAGE,
                  token_status == PLEX_TOKEN_LOAD_CORRUPT ? PLEX_ACCOUNT_DIAG_TOKEN_CORRUPT :
                                                           PLEX_ACCOUNT_DIAG_TOKEN_STORAGE);
        publish(PLEX_ACCOUNT_STORAGE_ERROR);
        return 1;
    }
    set_stage(PLEX_ACCOUNT_STAGE_SAVED_TOKEN_FOUND, PLEX_ACCOUNT_DIAG_NONE);
    if (cancelled()) return 1;
    set_stage(PLEX_ACCOUNT_STAGE_SYSTEM_CLOCK, PLEX_ACCOUNT_DIAG_NONE);
    if (!unix_time(&now)) {
        set_stage(PLEX_ACCOUNT_STAGE_SYSTEM_CLOCK, PLEX_ACCOUNT_DIAG_SYSTEM_CLOCK);
        publish(PLEX_ACCOUNT_TIME_ERROR);
        return 1;
    }
    if (cancelled()) return 1;
    if (!network_start()) { publish(PLEX_ACCOUNT_NETWORK_ERROR); return 1; }
    PlexTokenStatus valid = validate_with_retries(t, identity->client_id, stored_token);
    if (valid == PLEX_TOKEN_VALID) publish(PLEX_ACCOUNT_CONNECTED);
    else if (valid == PLEX_TOKEN_INVALID) refresh_saved_token(identity, t, now);
    else if (valid == PLEX_TOKEN_RETRY) publish(PLEX_ACCOUNT_NETWORK_ERROR);
    network_end();
    return 1;
}

static void link_account(const PlexIdentity *identity, PlexPinTransport *t) {
    uint64_t now = 0;
    set_stage(PLEX_ACCOUNT_STAGE_SYSTEM_CLOCK, PLEX_ACCOUNT_DIAG_NONE);
    if (!unix_time(&now)) {
        set_stage(PLEX_ACCOUNT_STAGE_SYSTEM_CLOCK, PLEX_ACCOUNT_DIAG_SYSTEM_CLOCK);
        publish(PLEX_ACCOUNT_TIME_ERROR);
        return;
    }
    if (cancelled()) return;
    if (!network_start()) { publish(PLEX_ACCOUNT_NETWORK_ERROR); return; }
    if (cancelled()) { network_end(); return; }

    PlexPinFlow flow;
    memset(&flow, 0, sizeof flow);
    set_stage(PLEX_ACCOUNT_STAGE_PIN_STARTED, PLEX_ACCOUNT_DIAG_NONE);
    publish(PLEX_ACCOUNT_REQUESTING);
    set_stage(PLEX_ACCOUNT_STAGE_PIN_REQUEST, PLEX_ACCOUNT_DIAG_NONE);
    bool received=plex_pin_flow_begin(&flow, identity, monotonic_ms(), plex_pin_https_request, t, 0);
    if (!received && !cancelled() && flow.failure==PLEX_PIN_FAILURE_NETWORK) {
        publish(PLEX_ACCOUNT_RETRYING);
        pause_for_retry();
        if (!cancelled()) {
            publish(PLEX_ACCOUNT_REQUESTING);
            received=plex_pin_flow_begin(&flow, identity, monotonic_ms(), plex_pin_https_request, t, 0);
        }
    }
    if (!received) {
        if (!cancelled()) {
            set_stage(PLEX_ACCOUNT_STAGE_PIN_REQUEST, PLEX_ACCOUNT_DIAG_PIN_REQUEST);
            publish(flow.failure == PLEX_PIN_FAILURE_RESPONSE ?
                    PLEX_ACCOUNT_API_ERROR : PLEX_ACCOUNT_NETWORK_ERROR);
        }
        goto cleanup;
    }
    memcpy(s_auth_url, flow.authorization_url, sizeof s_auth_url);
    memcpy(s_code, flow.model.code, sizeof s_code);
    publish(PLEX_ACCOUNT_WAITING);

    char token[PLEX_TOKEN_CAP];
    memset(token, 0, sizeof token);
    while (!cancelled()) {
        if (flow.model.state != PLEX_AUTH_WAITING) break;
        set_stage(PLEX_ACCOUNT_STAGE_PIN_POLL, PLEX_ACCOUNT_DIAG_NONE);
        uint64_t unix_seconds = 0;
        if (!unix_time(&unix_seconds)) {
            set_stage(PLEX_ACCOUNT_STAGE_SYSTEM_CLOCK, PLEX_ACCOUNT_DIAG_SYSTEM_CLOCK);
            publish(PLEX_ACCOUNT_TIME_ERROR);
            break;
        }
        plex_pin_flow_poll(&flow, monotonic_ms(), unix_seconds, plex_pin_https_request,
                           t, token, sizeof token);
        if (flow.model.state == PLEX_AUTH_WAITING) {
            publish(flow.model.consecutive_errors ? PLEX_ACCOUNT_RETRYING : PLEX_ACCOUNT_WAITING);
            pause_for_retry();
        }
    }

    if (cancelled() || flow.model.state == PLEX_AUTH_CANCELLED) publish(PLEX_ACCOUNT_CANCELLED);
    else if (flow.model.state == PLEX_AUTH_EXPIRED) publish(PLEX_ACCOUNT_EXPIRED);
    else if (flow.model.state == PLEX_AUTH_ERROR &&
             plex_account_lifecycle_result(&s_lifecycle) != PLEX_ACCOUNT_TIME_ERROR) {
        set_stage(PLEX_ACCOUNT_STAGE_PIN_POLL,
                  flow.failure == PLEX_PIN_FAILURE_NETWORK ? PLEX_ACCOUNT_DIAG_NETWORK_REQUEST :
                                                             PLEX_ACCOUNT_DIAG_PIN_POLL);
        publish(flow.failure == PLEX_PIN_FAILURE_NETWORK ? PLEX_ACCOUNT_NETWORK_ERROR : PLEX_ACCOUNT_API_ERROR);
    }
    else if (flow.model.state == PLEX_AUTH_VERIFYING && token[0]) {
        PlexTokenStatus valid = validate_with_retries(t, identity->client_id, token);
        if (valid == PLEX_TOKEN_VALID) {
            plex_auth_validation_result(&flow.model, 200);
            save_validated_token(identity->client_id, token);
        } else if (valid == PLEX_TOKEN_INVALID) {
            plex_auth_validation_result(&flow.model, 401);
            publish(PLEX_ACCOUNT_REAUTH_REQUIRED);
        } else if (valid == PLEX_TOKEN_RETRY) publish(PLEX_ACCOUNT_NETWORK_ERROR);
    }
    crypto_wipe(token, sizeof token);
cleanup:
    crypto_wipe(&flow, sizeof flow);
    network_end();
}

static void account_worker(void *arg) {
    const int job = (int)(intptr_t)arg;
    PlexIdentity identity;
    PlexPinTransport t = { kCaFile, &s_lifecycle.cancel_requested };
    char stored_token[PLEX_TOKEN_CAP];
    int identity_loaded = 0;
    memset(&identity, 0, sizeof identity);
    memset(stored_token, 0, sizeof stored_token);
    set_stage(PLEX_ACCOUNT_STAGE_WORKER_ENTERED, PLEX_ACCOUNT_DIAG_NONE);
    if (cancelled()) goto done;

    if (job == JOB_LOGOUT) {
        publish(PLEX_ACCOUNT_LOGGING_OUT);
        set_stage(PLEX_ACCOUNT_STAGE_LOGOUT_STORAGE, PLEX_ACCOUNT_DIAG_NONE);
        if (!cancelled() && plex_token_ps3_remove()) {
            // Discovery has joined. The private resource cache uses one two-way bucket.
            unlink(MAGNOLIA_RESOURCE_CACHE "/details/00");
            unlink(MAGNOLIA_RESOURCE_CACHE "/details/01");
            unlink(MAGNOLIA_RESOURCE_CACHE "/details/.poster.tmp");
            publish(PLEX_ACCOUNT_IDLE);
        }
        else if (!cancelled()) {
            set_stage(PLEX_ACCOUNT_STAGE_LOGOUT_STORAGE, PLEX_ACCOUNT_DIAG_TOKEN_STORAGE);
            publish(PLEX_ACCOUNT_STORAGE_ERROR);
        }
        goto done;
    }
    set_stage(PLEX_ACCOUNT_STAGE_STORAGE_STARTED, PLEX_ACCOUNT_DIAG_NONE);
    identity_loaded = plex_identity_ps3_load_or_create(&identity);
    set_stage(PLEX_ACCOUNT_STAGE_STORAGE_DONE, PLEX_ACCOUNT_DIAG_NONE);
    if (!identity_loaded) {
        set_stage(PLEX_ACCOUNT_STAGE_IDENTITY_STORAGE, PLEX_ACCOUNT_DIAG_IDENTITY_STORAGE);
        publish(PLEX_ACCOUNT_STORAGE_ERROR);
        goto done;
    }
    if (cancelled()) goto done;

    if (job == JOB_STARTUP) {
        if (!restore_session(&identity, stored_token, &t) && !cancelled())
            link_account(&identity, &t);
    } else link_account(&identity, &t);
done:
    plex_account_lifecycle_ack_cancel(&s_lifecycle, s_worker_generation);
    set_stage(PLEX_ACCOUNT_STAGE_CLEANUP, PLEX_ACCOUNT_DIAG_NONE);
    crypto_wipe(stored_token, sizeof stored_token);
    plex_identity_clear(&identity);
    plex_account_lifecycle_finish(&s_lifecycle, s_worker_generation);
    sysThreadExit(0);
}

static void start_job(int job, int visible_state) {
    if (plex_account_busy()) return;
    if (s_started) { u64 result; sysThreadJoin(s_thread, &result); s_started = false; }
    memset(s_auth_url, 0, sizeof s_auth_url);
    memset(s_code, 0, sizeof s_code);
    s_last_job = job;
    s_worker_generation = plex_account_lifecycle_begin(&s_lifecycle, visible_state,
                                                        PLEX_ACCOUNT_STAGE_CREATE_REQUESTED);
    char name[] = "plex_account";
    s32 rc = sysThreadCreate(&s_thread, account_worker, (void *)(intptr_t)job,
                             1500, 128 * 1024, THREAD_JOINABLE, name);
    if (rc != 0) plex_account_lifecycle_create_failed(&s_lifecycle, s_worker_generation, rc);
    else {
        s_started = true;
        plex_account_lifecycle_stage_if(&s_lifecycle, s_worker_generation,
                                        PLEX_ACCOUNT_STAGE_CREATE_REQUESTED,
                                        PLEX_ACCOUNT_STAGE_THREAD_CREATED);
    }
}

void plex_account_startup(void) { start_job(JOB_STARTUP, PLEX_ACCOUNT_STARTING); }
void plex_account_link(void) { start_job(JOB_LINK, PLEX_ACCOUNT_REQUESTING); }
void plex_account_retry(void) {
    if (s_last_job==JOB_LOGOUT) start_job(JOB_LOGOUT,PLEX_ACCOUNT_LOGGING_OUT);
    else start_job(s_last_job == JOB_STARTUP ? JOB_STARTUP : JOB_LINK,
                   s_last_job == JOB_STARTUP ? PLEX_ACCOUNT_STARTING : PLEX_ACCOUNT_REQUESTING);
}
void plex_account_logout(void) { start_job(JOB_LOGOUT, PLEX_ACCOUNT_LOGGING_OUT); }

void plex_account_cancel(void) {
    if (!plex_account_lifecycle_cancel(&s_lifecycle, s_worker_generation)) return;
    plex_https_cancel((volatile int *)&s_lifecycle.cancel_requested);
}

void plex_account_stop(void) {
    if (s_started) {
        /* The UI loop waits for cooperative completion; never block it on a live worker. */
        if (plex_account_busy()) return;
        u64 result;
        sysThreadJoin(s_thread, &result);
        s_started = false;
    }
}
