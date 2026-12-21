// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_service.h"

/* Private business state. One zero-initialized instance per logical attempt,
 * serialized by an idle worker. Never persist or send it on the event bus.
 * Display the returned code, receive a grant, then obtain the user's decision.
 * Save and confirm are distinct so that power loss between them is harmless.
 * After reboot use login with the loaded identity, never replay a reference. */
typedef struct {
    xiaotai_cloud_service_session *session;
    xiaotai_cloud_service_grant_ref ref;
    xiaotai_cloud_service_delivery delivery;
    xiaotai_cloud_service_bind_reason reason;
    enum { FIRST_IDLE, FIRST_WAITING, FIRST_PENDING, FIRST_SAVED, FIRST_SENT, FIRST_STOPPED } phase;
    bool storage_failed;
} first_bind_t;

xiaotai_err_t first_bind_start(first_bind_t *b, xiaotai_cloud_service_session *session,
                               const char *fingerprint, char *code, size_t capacity, uint32_t ms);
xiaotai_err_t first_bind_receive(first_bind_t *b, uint32_t ms);
xiaotai_err_t first_bind_save(first_bind_t *b, bool approved);
xiaotai_err_t first_bind_confirm(first_bind_t *b, uint32_t ms);
xiaotai_err_t first_bind_retry(first_bind_t *b, uint32_t ms);
/* Close after refusal, failure, or the final delivery decision. Repeat on BUSY.
 * Preserves the outcome for the caller. Start a fresh attempt after failure. */
xiaotai_err_t first_bind_close(first_bind_t *b);
xiaotai_err_t first_bind_login(xiaotai_cloud_service_session *session, const char *fingerprint, uint32_t ms);
