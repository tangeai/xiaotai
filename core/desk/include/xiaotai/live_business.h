// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_LIVE_CONFIG_VERSION 1U

typedef struct {
    uint16_t version, size;
    uint32_t ring_timeout_ms;   /* from first incoming notice */
    uint32_t answer_timeout_ms; /* from owner acceptance through setup */
} xiaotai_live_config_t;

/* [init] Once before input starts. Copy config and register the supported
 * ui_contract.h actions and snapshot. INVALID_ARG for null or zero timeout,
 * NOT_SUPPORTED unless version == XIAOTAI_LIVE_CONFIG_VERSION, INVALID_SIZE
 * unless size == sizeof(*config), INVALID_STATE on repeat.
 *
 * [owner] Serialize all transitions. Callbacks only post events. Allocate
 * strictly increasing nonzero generations per attempt. Match both session
 * and connection generation, discard late results even after cancellation.
 * Deduplicate repeated notices. During RINGING, ANSWERING, CONNECTING or
 * TALKING automatically reject a distinct incoming call as busy, increment
 * busy_rejects and set second_reason to BUSY_REJECT. Keep the primary
 * generation, deadlines, peer, state and end_reason unchanged.
 *
 * RINGING only notifies. Rejection, withdrawal or RING_TIMEOUT leaves an
 * existing activity alone. Dispatch ANSWER only for a matching, unexpired
 * ringing call. Disable duplicate answers and replace the ring deadline
 * with the independent answer deadline. Enter ANSWERING and request
 * asynchronous handover via ③. Enter CONNECTING only after old resources
 * are released. No polling on the input or owner task. Neither queueing
 * nor setup clears the incoming indication.
 * Commit TALKING and clear ringing atomically only when previous_released,
 * cloud_connected AND media_ready hold for this generation before expiry.
 * Playback or amplifier enable failure (#144) must keep media_ready false.
 * Roll back safely, exit with MEDIA_FAILED and record any shutdown or
 * cleanup errors without masking the original failure.
 * Timeout in either setup phase ends with ANSWER_TIMEOUT. On any terminal
 * result clear ringing, publish IDLE with the reason and invalidate work. */
xiaotai_err_t xiaotai_live_register(const xiaotai_live_config_t *config);

/* [owner] Production first binding (#152). Start one fresh generation after
 * a verified absent identity. OK schedules work, BUSY while occupied,
 * INVALID_ARG for zero, INVALID_STATE for stale or already bound. Never
 * call the setup drill, loopback grant or self-test from this path.
 *
 * Reuse core/cloud first_bind on a worker. WAITING -> PENDING_CONFIRM on
 * valid grant. Only local BIND_CONFIRM permits SAVING. Revalidate the grant
 * before saving. BIND_CANCEL in WAITING or PENDING_CONFIRM
 * closes the attempt without installing or acknowledging. On SAVE_FAILED
 * never activate cached data or acknowledge. BIND_RETRY rechecks storage and
 * starts a fresh attempt after close, requiring fresh approval if unbound.
 * BOUND requires durable commit and matching readback of both fields.
 * Hold the verified identity through receipt submission. Delivery remains
 * independent of BOUND and login. For unknown delivery retry only the
 * receipt under the same verified identity, never after confirmation. */
xiaotai_err_t xiaotai_live_first_bind_start(uint64_t generation);

#ifdef __cplusplus
}
#endif
