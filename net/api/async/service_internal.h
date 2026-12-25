// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_service.h"
#include "terminal_net.h"
#include "xiaotai/api.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/worker.h"
#include <stdatomic.h>

/* The queued terminal dispatcher owns a transport lifetime, not a public
 * cloud session handle. Never cast or pass this state to cloud_service.c. */
typedef struct XtService XtService;
typedef xiaotai_cloud_service_identity XtIdentity;
typedef xiaotai_cloud_service_grant_ref XtGrant;
typedef xiaotai_cloud_service_bind_reason XtReason;
typedef xiaotai_cloud_service_delivery XtDelivery;
typedef struct XtTemporary XtTemporary;
typedef struct {
    int64_t expires;
    char fingerprint[18];
    xiaotai_api_binding_t report;
    XtIdentity expected, granted;
    XtGrant ref;
    XtReason fault;
    XtTemporary *client;
    bool consumed, delivered, confirmed;
} XtBinding;

/* Payload only. The service mutex, task links and atomics stay internal. */
typedef struct { char bytes[65536]; } XtReplyBuffer;

struct XtService {
    xiaotai_mutex_t gate;
    bool busy, changing, rejecting, closing, logged_in;
    uint64_t tag, counter;
    uint32_t epoch;
    bool (*cancelled)(uint32_t epoch);
    xiaotai_cloud_service_session_options options;
    char url[256], device_id[65], token[XIAOTAI_API_TOKEN_MAX];
    XtEndpoints endpoints;
    xiaotai_api_result_t result;
    XtBinding binding;
    int camera_rotation, screen_width, screen_height;
    /* The terminal pumps renewals in its serial loop. Standalone users get
     * one joinable worker on the first joined transition. */
    bool pumped;
    xt_worker_t *renewal;
    atomic_bool quit;
    struct {
        char id[64], session[33];
        uint64_t version;
        uint32_t heartbeat, serial;
        int64_t next;
    } room;
    int (*stop_online)(XtService *);
    XtReplyBuffer *reply;
};

typedef struct {
    const char *origin;
    char canonical[XT_C_ADDRESS];
} XtOrigin;
void xt_service_identity_clear(XtIdentity *id);
int xt_service_session_create(const xiaotai_cloud_service_session_options *opts, XtService **out);
int xt_service_session_destroy(XtService **slot);
int xt_service_session_login(XtService *s,const xiaotai_cloud_service_login_fields *in, uint32_t ms);
int xt_service_bind_report(XtService *s,const xiaotai_cloud_service_report_fields *in, uint32_t ms);
int xt_service_bind_code(XtService *s,char *code,size_t cap,xiaotai_cloud_service_expiry *expiry);
int xt_service_bind_close(XtService *s);
int xt_service_bind_open(XtService *s,uint32_t ms,XtReason *why);
int xt_service_bind_receive(XtService *s,uint32_t ms,XtGrant *out,XtReason *why);
int xt_service_bind_read_identity(XtService *s,XtGrant ref,XtIdentity *out);
int xt_service_bind_confirm(XtService *s,XtGrant ref,uint32_t ms, XtDelivery *delivery,XtReason *why);
int xt_service_bind_retry(XtService *s,XtGrant ref,const XtIdentity *expected,
     xiaotai_cloud_service_save_state saved,uint32_t ms, XtDelivery *delivery,XtReason *why);
int xt_service_online_stop(XtService *s);
int xt_service_online_start(XtService *s,uint32_t ms);

void xt_service_wipe(void *data, size_t n);
int xt_service_begin(XtService *s, bool changing);
int xt_service_end(XtService *s, int result);
bool xt_service_cancelled(XtService *s);
int xt_identity_copy(XtIdentity *out, const XtIdentity *in);
bool xt_identity_equal(const XtIdentity *a, const XtIdentity *b);
int xt_http_exchange(void *ctx, const xiaotai_api_request_t *r, xiaotai_api_reply_t *reply);
xiaotai_api_t xt_http_api(XtService *s, XtOrigin *origin, const char *base);
int xt_binding_retire(XtService *s, bool invalidate);
int xt_binding_poll(XtService *s, XtReason *reason);

int xt_service_execute(XtService *s, const XtCloudJob *job, XtCloudEvent *out);
bool xt_service_room_tick(XtService *s, XtCloudEvent *out);
int xt_service_profile(XtService *s, const xiaotai_cloud_service_profile_fields *fields, XtCloudEvent *out);
int xt_service_reject_acquire(XtService *s);
void xt_service_reject_release(XtService *s);
int xt_service_reject_send(XtService *s, const XtCloudJob *job, XtCloudEvent *out);
