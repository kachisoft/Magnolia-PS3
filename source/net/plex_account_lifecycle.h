#pragma once

#include "plex_account.h"

/* Shared by the PS3 worker and host regression tests. A generation identifies
   one job; late results from an older job are ignored. Stage remains the last
   active operation while cancellation is pending, so diagnostics stay useful. */
typedef struct PlexAccountLifecycle {
    volatile unsigned int generation;
    volatile int state;
    volatile int result_state;
    volatile int result_ready;
    volatile int stage;
    volatile int diagnostic_code;
    volatile int cancel_requested;
    volatile int cancel_acknowledged;
    volatile int thread_create_result;
} PlexAccountLifecycle;

#define PLEX_ACCOUNT_LIFECYCLE_INITIALIZER \
    {0, PLEX_ACCOUNT_IDLE, PLEX_ACCOUNT_API_ERROR, 0, PLEX_ACCOUNT_STAGE_NONE, 0, 0, 0, 0}

static inline unsigned int plex_account_lifecycle_begin(PlexAccountLifecycle *l,
                                                         int state, int stage) {
    unsigned int generation = __atomic_add_fetch(&l->generation, 1U, __ATOMIC_ACQ_REL);
    __atomic_store_n(&l->cancel_requested, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&l->cancel_acknowledged, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&l->thread_create_result, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&l->diagnostic_code, PLEX_ACCOUNT_DIAG_NONE, __ATOMIC_RELEASE);
    __atomic_store_n(&l->stage, stage, __ATOMIC_RELEASE);
    __atomic_store_n(&l->result_state, PLEX_ACCOUNT_API_ERROR, __ATOMIC_RELEASE);
    __atomic_store_n(&l->result_ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&l->state, state, __ATOMIC_RELEASE);
    return generation;
}

static inline int plex_account_lifecycle_stage(PlexAccountLifecycle *l,
                                                unsigned int generation,
                                                int stage, int diagnostic_code) {
    if (__atomic_load_n(&l->generation, __ATOMIC_ACQUIRE) != generation) return 0;
    if (diagnostic_code)
        __atomic_store_n(&l->diagnostic_code, diagnostic_code, __ATOMIC_RELEASE);
    __atomic_store_n(&l->stage, stage, __ATOMIC_RELEASE);
    return 1;
}

static inline int plex_account_lifecycle_stage_if(PlexAccountLifecycle *l,
                                                   unsigned int generation,
                                                   int expected_stage, int stage) {
    if (__atomic_load_n(&l->generation, __ATOMIC_ACQUIRE) != generation) return 0;
    return __atomic_compare_exchange_n(&l->stage, &expected_stage, stage, 0,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static inline int plex_account_lifecycle_state(PlexAccountLifecycle *l,
                                                unsigned int generation, int state) {
    if (__atomic_load_n(&l->generation, __ATOMIC_ACQUIRE) != generation) return 0;
    if (state == PLEX_ACCOUNT_IDLE || state == PLEX_ACCOUNT_CONNECTED ||
        state == PLEX_ACCOUNT_EXPIRED || state == PLEX_ACCOUNT_CANCELLED ||
        state == PLEX_ACCOUNT_NETWORK_ERROR || state == PLEX_ACCOUNT_TIME_ERROR ||
        state == PLEX_ACCOUNT_STORAGE_ERROR || state == PLEX_ACCOUNT_API_ERROR ||
        state == PLEX_ACCOUNT_REAUTH_REQUIRED) {
        __atomic_store_n(&l->result_state, state, __ATOMIC_RELEASE);
        __atomic_store_n(&l->result_ready, 1, __ATOMIC_RELEASE);
        return 1;
    }
    __atomic_store_n(&l->state, state, __ATOMIC_RELEASE);
    return 1;
}

static inline int plex_account_lifecycle_busy_state(int state) {
    return state == PLEX_ACCOUNT_STARTING || state == PLEX_ACCOUNT_REQUESTING ||
           state == PLEX_ACCOUNT_WAITING || state == PLEX_ACCOUNT_RETRYING ||
           state == PLEX_ACCOUNT_VERIFYING || state == PLEX_ACCOUNT_CANCELLING ||
           state == PLEX_ACCOUNT_LOGGING_OUT;
}

static inline int plex_account_lifecycle_cancelled(const PlexAccountLifecycle *l);

static inline int plex_account_lifecycle_cancel(PlexAccountLifecycle *l,
                                                 unsigned int generation) {
    if (__atomic_load_n(&l->generation, __ATOMIC_ACQUIRE) != generation ||
        __atomic_load_n(&l->result_ready, __ATOMIC_ACQUIRE) ||
        plex_account_lifecycle_cancelled(l) ||
        !plex_account_lifecycle_busy_state(__atomic_load_n(&l->state, __ATOMIC_ACQUIRE)))
        return 0;
    __atomic_store_n(&l->cancel_requested, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&l->state, PLEX_ACCOUNT_CANCELLING, __ATOMIC_RELEASE);
    return 1;
}

static inline int plex_account_lifecycle_cancelable(const PlexAccountLifecycle *l) {
    return plex_account_lifecycle_busy_state(__atomic_load_n(&l->state, __ATOMIC_ACQUIRE)) &&
           !__atomic_load_n(&l->result_ready, __ATOMIC_ACQUIRE) &&
           !plex_account_lifecycle_cancelled(l);
}

static inline int plex_account_lifecycle_cancelled(const PlexAccountLifecycle *l) {
    return __atomic_load_n(&l->cancel_requested, __ATOMIC_ACQUIRE) != 0;
}

static inline int plex_account_lifecycle_ack_cancel(PlexAccountLifecycle *l,
                                                     unsigned int generation) {
    if (__atomic_load_n(&l->generation, __ATOMIC_ACQUIRE) != generation ||
        !plex_account_lifecycle_cancelled(l)) return 0;
    __atomic_store_n(&l->cancel_acknowledged, 1, __ATOMIC_RELEASE);
    return 1;
}

static inline int plex_account_lifecycle_result(const PlexAccountLifecycle *l) {
    return __atomic_load_n(&l->result_state, __ATOMIC_ACQUIRE);
}

static inline int plex_account_lifecycle_finish(PlexAccountLifecycle *l,
                                                 unsigned int generation) {
    if (__atomic_load_n(&l->generation, __ATOMIC_ACQUIRE) != generation) return 0;
    __atomic_store_n(&l->stage, PLEX_ACCOUNT_STAGE_WORKER_EXITED, __ATOMIC_RELEASE);
    int result_state = __atomic_load_n(&l->result_state, __ATOMIC_ACQUIRE);
    if (plex_account_lifecycle_cancelled(l)) result_state = PLEX_ACCOUNT_CANCELLED;
    __atomic_store_n(&l->state, result_state, __ATOMIC_RELEASE);
    return 1;
}

static inline int plex_account_lifecycle_create_failed(PlexAccountLifecycle *l,
                                                        unsigned int generation, int result) {
    if (!plex_account_lifecycle_stage(l, generation,
            PLEX_ACCOUNT_STAGE_THREAD_CREATE_FAILED, PLEX_ACCOUNT_DIAG_THREAD_CREATE))
        return 0;
    __atomic_store_n(&l->result_state, PLEX_ACCOUNT_NETWORK_ERROR, __ATOMIC_RELEASE);
    __atomic_store_n(&l->thread_create_result, result, __ATOMIC_RELEASE);
    __atomic_store_n(&l->result_ready, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&l->state, PLEX_ACCOUNT_NETWORK_ERROR, __ATOMIC_RELEASE);
    return 1;
}
