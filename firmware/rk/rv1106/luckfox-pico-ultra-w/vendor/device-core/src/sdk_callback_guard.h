#ifndef SDK_CALLBACK_GUARD_H
#define SDK_CALLBACK_GUARD_H

#include <stddef.h>
#include <stdint.h>
#include <pthread.h>

#include "tirtc/tiRTC.h"
#include "tirtc_limits.h"

typedef void (*sdk_deferred_action)(void *arg);
typedef void (*sdk_deferred_copy_action)(void *context,
                                         const void *data, size_t length);

#define SDK_CALLBACK_QUEUE_CAPACITY 32
#define SDK_CALLBACK_COPY_CAPACITY 2048
/* The SDK is configured to allow at most this many allocated live handles.
 * One worker-owned Disconnect may have completed in the SDK but not returned
 * to us yet, so retain one additional in-flight record. */
#define SDK_DISCONNECT_OWNER_CAPACITY (TIRTC_REFERENCE_MAX_CONNECTIONS + 1)

typedef void (*sdk_owned_disconnect_action)(void *context,tirtc_conn_t conn,
                                           uint64_t owner_generation);
typedef struct {
    tirtc_conn_t conn;
    uint64_t serial, owner_generation;
    sdk_owned_disconnect_action action;
    void *context;
    unsigned int state; /* 0 free, 1 pending, 2 worker-owned */
    unsigned int sdk_completed;
} SdkDisconnectOwner;

typedef struct {
    sdk_deferred_action action;
    sdk_deferred_copy_action copy_action;
    void *arg;
    size_t length;
    unsigned char data[SDK_CALLBACK_COPY_CAPACITY];
} SdkDeferredTask;

/*
 * TiRTC invokes callbacks on SDK-owned threads.  Every registered callback
 * enters/leaves this guard.  Deferred control work runs on one bounded,
 * process-lifetime worker instead of creating threads from SDK callbacks.
 */
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t idle;
    unsigned int active;
    unsigned int pending;
    pthread_t worker;
    unsigned int worker_started;
    unsigned int stopping;
    size_t queue_head;
    size_t queue_tail;
    size_t queue_count;
    SdkDeferredTask queue[SDK_CALLBACK_QUEUE_CAPACITY];
    uint64_t disconnect_serial;
    size_t disconnect_count;
    SdkDisconnectOwner disconnects[SDK_DISCONNECT_OWNER_CAPACITY];
} SdkCallbackGuard;

#define SDK_CALLBACK_GUARD_INITIALIZER \
    { .lock = PTHREAD_MUTEX_INITIALIZER, .idle = PTHREAD_COND_INITIALIZER }

int sdk_callback_guard_start(SdkCallbackGuard *guard);
void sdk_callback_guard_stop(SdkCallbackGuard *guard);
void sdk_callback_enter(SdkCallbackGuard *guard);
void sdk_callback_leave(SdkCallbackGuard *guard);
void sdk_callback_wait_idle(SdkCallbackGuard *guard);
void sdk_callback_wait_all(SdkCallbackGuard *guard);

/* Enqueue an SDK-affecting action to run after the callback stack unwinds. */
int sdk_defer_action(SdkCallbackGuard *guard, sdk_deferred_action action, void *arg);
int sdk_defer_copy_action(SdkCallbackGuard *guard,
                          sdk_deferred_copy_action action, void *context,
                          const void *data, size_t length);
/* Sole-owner disposal for newly delivered handles not admitted to a business.
 * It uses fixed close-owner slots independent of the ordinary action queue.
 * Completion participates in wait_all/stop. Callers must not also close or
 * publish the same handle elsewhere. SDK callbacks are single-delivery and a
 * live handle address stays unique until its on_disconnected returns.
 * The checked variant may suppress a stale request that aliases a current
 * business connection; action/context remain valid until wait_all completes. */
int sdk_defer_disconnect(SdkCallbackGuard *guard, tirtc_conn_t hconn);
int sdk_defer_disconnect_owned(SdkCallbackGuard *guard,tirtc_conn_t hconn,
                               uint64_t owner_generation,
                               sdk_owned_disconnect_action action,void *context);
/* Called from the unified SDK on_disconnected entry, including orphan handles
 * with no runtime routing entry. Enables legitimate address reuse before an
 * in-flight Disconnect invocation returns; never performs an SDK operation. */
void sdk_callback_disconnect_completed(SdkCallbackGuard *guard,tirtc_conn_t hconn);

#endif
