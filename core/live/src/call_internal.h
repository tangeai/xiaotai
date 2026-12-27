// SPDX-License-Identifier: MIT
#pragma once

#include "live_session_internal.h"

/* Private to call implementation files. _locked requires live_lock, _owner
 * runs in the serialized session, _worker runs on the I/O thread. */
void live_call_on_ring_timeout(void *ctx);
void live_call_reject_voip_owner(live_sess_voip_rejection_t op);
const char *live_call_resolve_peer_name_locked(const char *peer_id);
uint8_t live_call_video_dir(bool up_video, uint8_t down_video);
xiaotai_err_t live_call_restart_answer_locked(uint64_t gen, uint32_t ms);
void live_call_device_answer_owner(uint64_t gen, bool confirmed);
void live_call_info_worker(const live_ai_io_op_t *op);
void live_call_connect_owner(uint64_t gen);
void live_call_request_answer_lease_owner(uint64_t gen);

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
live_waiting_call_t live_call_take_waiting_locked(unsigned slot);
bool live_call_wait_for_answer_locked(const xiaotai_cloud_service_call_signal *device,
                                      const live_sess_voip_rejection_t *wx,
                                      const char *name, bool video);
#endif
