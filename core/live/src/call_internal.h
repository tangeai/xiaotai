// SPDX-License-Identifier: MIT
#pragma once

#include "live_session_internal.h"
#include "call_video.h"

/* Private to call implementation files. _locked requires live_lock, _owner
 * runs in the serialized session, _worker runs on the I/O thread. */
void live_call_on_ring_timeout(void *ctx);
void live_auto_answer_owner(uint64_t gen);
void live_call_reject_voip_owner(live_sess_voip_rejection_t op);
const char *live_call_resolve_peer_name_locked(const char *peer_id);
xiaotai_err_t live_call_restart_answer_locked(uint64_t gen, uint32_t ms);
void live_call_device_answer_owner(uint64_t gen, bool confirmed);
void live_call_info_worker(const live_ai_io_op_t *op);
void live_call_connect_owner(uint64_t gen);
void live_call_request_answer_lease_owner(uint64_t gen);

#ifdef LIVE_WAITING_CALLS
bool live_waiting_device_locked(const xiaotai_cloud_service_call_signal *sig);
bool live_waiting_voip_locked(const xiaotai_cloud_service_voip_signal *sig);
bool live_call_wait_for_answer_locked(const xiaotai_cloud_service_call_signal *device,
                                      const live_sess_voip_rejection_t *wx,
                                      const char *name, bool video, live_call_video_t pair);
bool live_call_expire_waiting_locked(uint64_t gen, live_sess_voip_rejection_t *out);
#else
static inline bool live_call_expire_waiting_locked(uint64_t gen, live_sess_voip_rejection_t *out)
{
    (void)gen;
    (void)out;
    return false;
}
static inline bool live_waiting_device_locked(const xiaotai_cloud_service_call_signal *sig)
{
    (void)sig;
    return false;
}
static inline bool live_waiting_voip_locked(const xiaotai_cloud_service_voip_signal *sig)
{
    (void)sig;
    return false;
}
static inline bool live_call_wait_for_answer_locked(const xiaotai_cloud_service_call_signal *device,
                                                    const live_sess_voip_rejection_t *invitation,
                                                    const char *name, bool video, live_call_video_t pair)
{
    (void)device;
    (void)invitation;
    (void)name;
    (void)video;
    (void)pair;
    return false;
}
#endif
