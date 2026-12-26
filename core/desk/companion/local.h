// SPDX-License-Identifier: MIT
#pragma once
/* Private to the selected desk implementation. The only UI wire format is v3. */
#include "xiaotai/ui_contract.h"
#include <stdbool.h>

uint64_t live_local_actions_locked(bool foreground);
xiaotai_err_t live_local_validate(const xiaotai_ui_request_t *request);
bool live_local_profile_valid(const xiaotai_ui_request_t *request,
                              const xiaotai_ui_wifi_profile_t *profile);
xiaotai_err_t live_local_target_locked(const xiaotai_ui_request_t *request,
                                       const xiaotai_ui_wifi_profile_t *profile);
void live_local_dispatch_owner(const xiaotai_ui_request_t *request,
                               const xiaotai_ui_wifi_profile_t *profile);
/* Set once by assembly, before the owner and worker tasks start. */
void live_local_layout(bool portrait);
bool live_local_portrait(void);
void live_local_tick(void);
void live_local_shutdown(void);
/* Seal before retiring a session. Only the online worker reopens admission
 * after a successful login. The owner polls idle without waiting for I/O. */
void live_local_sound_pause(void);
void live_local_sound_resume(void);
bool live_local_sound_idle(void);
void live_local_interrupt_owner(uint64_t generation);
void live_local_finish_ai_owner(void);
xiaotai_err_t live_observation_init(void);
uint64_t live_observation_actions_locked(bool foreground);
xiaotai_err_t live_observation_target_locked(const xiaotai_ui_request_t *request);
void live_observation_dispatch_owner(const xiaotai_ui_request_t *request);
void live_observation_tick_owner(void);
void live_observation_reset_owner(void);
