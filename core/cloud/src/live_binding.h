// SPDX-License-Identifier: MIT
#pragma once
/* Production first-binding controller (#152) built over core/cloud first_bind
 * and core/identity first_identity. Never invokes setup drill, loopback grant
 * or self-test. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "first_bind.h"
#include "xiaotai/live_business.h"
#include "xiaotai/ui_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Optional secondary-development switch (#311):
 * Default 0: after receiving a valid cloud auth_grant, immediately perform
 * durable local identity persistence and cloud confirmation receipt without
 * blocking on device-side key/touch confirmation.
 * Set to 1 (e.g., -DXIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1 or CMake option
 * XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=ON) to require explicit local physical
 * key/touch confirmation (XIAOTAI_UI_BIND_PENDING_CONFIRM). */
#ifndef XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM
#define XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM 0
#endif

typedef void (*xiaotai_live_binding_state_fn)(const xiaotai_ui_binding_t *binding, void *ctx);
typedef void (*xiaotai_live_binding_expiry_fn)(const xiaotai_cloud_service_expiry *expiry,
                                               uint8_t bind_reason, void *ctx);
typedef void (*xiaotai_live_binding_replay_fn)(const char *code, void *ctx);

typedef xiaotai_err_t (*xiaotai_live_bind_fetch_tts_fn)(xiaotai_cloud_service_session *session,
                                                        const char *code, uint32_t timeout_ms,
                                                        xiaotai_cloud_service_bind_pcm *out);

typedef struct {
    xiaotai_cloud_service_session *session;
    const char *fingerprint;
    const first_service_t *service;
    first_read_fn load;
    first_pair_fn install;
    first_pair_fn hold;
    void (*release)(void);
    uint32_t step_timeout_ms;
    uint32_t poll_timeout_ms;
    xiaotai_live_binding_state_fn on_state;
    void *on_state_ctx;
    bool require_local_confirm;
    xiaotai_live_binding_expiry_fn on_expiry;
    xiaotai_live_binding_replay_fn on_replay_code;
    xiaotai_live_bind_fetch_tts_fn bind_fetch_tts;
    /* Serial prompt control supplied by the production assembly. */
    bool headless;
    bool (*voice_load)(const uint8_t *wav, size_t bytes);
    bool (*voice_start)(uint64_t generation, bool headless);
    void (*voice_stop)(uint64_t generation);
    uint32_t (*rebind_generation)(void);
    uint32_t (*identity_generation)(void);
    first_replace_fn replace;
    xiaotai_err_t (*recover)(void);
} xiaotai_live_binding_env_t;

/* Production environment builder wiring the real cloud_service.h operations. */
static inline xiaotai_live_binding_env_t xiaotai_live_binding_env_production(
    xiaotai_cloud_service_session *session,
    const char *fingerprint,
    uint32_t step_timeout_ms,
    uint32_t poll_timeout_ms,
    first_read_fn load,
    first_pair_fn install,
    first_pair_fn hold,
    void (*release)(void),
    xiaotai_live_binding_state_fn on_state,
    void *on_state_ctx)
{
    return (xiaotai_live_binding_env_t){
        .session = session,
        .fingerprint = fingerprint,
        .service = first_service_production(),
        .load = load,
        .install = install,
        .hold = hold,
        .release = release,
        .step_timeout_ms = step_timeout_ms,
        .poll_timeout_ms = poll_timeout_ms,
        .on_state = on_state,
        .on_state_ctx = on_state_ctx,
        .require_local_confirm = (XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM != 0),
    };
}

xiaotai_err_t xiaotai_live_binding_configure(const xiaotai_live_binding_env_t *env);
void xiaotai_live_binding_reset(void);
void xiaotai_live_binding_reset_timeout(uint32_t wait_ms);
xiaotai_err_t xiaotai_live_binding_wait_workers_idle(uint32_t timeout_ms);
xiaotai_err_t xiaotai_live_binding_action(uint8_t action, uint64_t generation, bool from_external);
xiaotai_err_t xiaotai_live_binding_close_bound(void);
bool xiaotai_live_binding_close_pending(void);
xiaotai_err_t xiaotai_live_binding_state(xiaotai_ui_binding_t *out);
/* Includes manual retries, even after identity invalidation cleared the UI state. */
uint64_t xiaotai_live_binding_last_generation(void);
xiaotai_err_t xiaotai_live_binding_expiry(xiaotai_cloud_service_expiry *out);
xiaotai_err_t xiaotai_live_binding_mark_unbound(void);
xiaotai_err_t xiaotai_live_binding_recover_login(void);
xiaotai_err_t xiaotai_live_binding_wait_idle(uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
