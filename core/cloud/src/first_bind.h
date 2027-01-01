// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_service.h"

/* Dependencies are bound once by the worker that owns the session. The
 * storage callbacks operate on bounded text. No storage or transport handle
 * crosses into the state machine. */
typedef xiaotai_err_t (*first_read_fn)(char *, size_t, char *, size_t);
typedef xiaotai_err_t (*first_pair_fn)(const char *, const char *);
typedef xiaotai_err_t (*first_replace_fn)(uint32_t, const char *, const char *);
typedef xiaotai_cloud_service_session first_session_t;
typedef xiaotai_cloud_service_bind_reason first_reason_t;
typedef xiaotai_cloud_service_grant_ref first_ref_t;
typedef xiaotai_cloud_service_delivery first_delivery_t;
typedef xiaotai_cloud_service_identity first_credentials_t;

typedef struct {
    xiaotai_err_t (*report)(first_session_t *, const xiaotai_cloud_service_report_fields *, uint32_t);
    xiaotai_err_t (*rebind)(first_session_t *, const xiaotai_cloud_service_report_fields *, uint32_t, uint32_t);
    xiaotai_err_t (*read_rebind)(first_session_t *, first_ref_t, uint32_t, first_credentials_t *, bool *);
    xiaotai_err_t (*code)(first_session_t *, char *, size_t, xiaotai_cloud_service_expiry *);
    xiaotai_err_t (*open)(first_session_t *, uint32_t, first_reason_t *);
    xiaotai_err_t (*receive)(first_session_t *, uint32_t, first_ref_t *, first_reason_t *);
    xiaotai_err_t (*read)(first_session_t *, first_ref_t, first_credentials_t *);
    xiaotai_err_t (*confirm)(first_session_t *, first_ref_t, uint32_t, first_delivery_t *, first_reason_t *);
    xiaotai_err_t (*retry)(first_session_t *, first_ref_t, const first_credentials_t *,
                           xiaotai_cloud_service_save_state, uint32_t, first_delivery_t *, first_reason_t *);
    xiaotai_err_t (*close)(first_session_t *);
    xiaotai_err_t (*login)(first_session_t *, const xiaotai_cloud_service_login_fields *, uint32_t);
    void (*clear)(first_credentials_t *);
} first_service_t;

/* Private business state. One initialized instance per logical attempt,
 * serialized by an idle worker. Never persist or send it on the event bus.
 * Display the returned code, receive a grant, then obtain the user's decision.
 * Save and confirm are distinct so that power loss between them is harmless.
 * After reboot use login with the loaded identity, never replay a reference. */
typedef struct {
    const first_service_t *service;
    first_read_fn load;
    first_pair_fn install, hold;
    void (*release)(void);
    xiaotai_cloud_service_session *session;
    xiaotai_cloud_service_grant_ref ref;
    xiaotai_cloud_service_delivery delivery;
    xiaotai_cloud_service_bind_reason reason;
    xiaotai_cloud_service_expiry expiry;
    int64_t code_deadline_us;
    enum { FIRST_IDLE, FIRST_WAITING, FIRST_PENDING, FIRST_SAVED, FIRST_SENT, FIRST_STOPPED } phase;
    bool storage_failed;
    uint32_t (*rebind_generation)(void);
    uint32_t (*identity_generation)(void);
    first_replace_fn replace;
    uint32_t signing_generation, saved_generation;
} first_bind_t;

/* Production assembly. Keep the service immutable and share it across
 * attempts. Storage is supplied by the owning business worker. */
static inline const first_service_t *first_service_production(void)
{
    static const first_service_t service = {
        .report = xiaotai_cloud_service_bind_report,
        .rebind = xiaotai_cloud_service_rebind_report,
        .read_rebind = xiaotai_cloud_service_rebind_read_identity,
        .code = xiaotai_cloud_service_bind_code,
        .open = xiaotai_cloud_service_bind_open,
        .receive = xiaotai_cloud_service_bind_receive,
        .read = xiaotai_cloud_service_bind_read_identity,
        .confirm = xiaotai_cloud_service_bind_confirm,
        .retry = xiaotai_cloud_service_bind_retry,
        .close = xiaotai_cloud_service_bind_close,
        .login = xiaotai_cloud_service_session_login,
        .clear = xiaotai_cloud_service_identity_clear,
    };
    return &service;
}

static inline first_bind_t first_bind_init(first_read_fn load, first_pair_fn install,
                                           first_pair_fn hold, void (*release)(void))
{
    return (first_bind_t){.service = first_service_production(), .load = load, .install = install,
                          .hold = hold, .release = release};
}

xiaotai_err_t first_bind_start(first_bind_t *b, xiaotai_cloud_service_session *session,
                               const char *fingerprint, char *code, size_t capacity, uint32_t ms);
xiaotai_err_t first_bind_receive(first_bind_t *b, uint32_t ms);
xiaotai_err_t first_bind_save(first_bind_t *b, bool approved);
xiaotai_err_t first_bind_confirm(first_bind_t *b, uint32_t ms);
xiaotai_err_t first_bind_retry(first_bind_t *b, uint32_t ms);
/* Close after refusal, failure, or the final delivery decision. Repeat on BUSY.
 * Preserves the outcome for the caller. Start a fresh attempt after failure. */
xiaotai_err_t first_bind_close(first_bind_t *b);
xiaotai_err_t first_bind_login(first_bind_t *b, first_session_t *session, const char *fingerprint, uint32_t ms);
