// SPDX-License-Identifier: MIT
#pragma once
/* Optional private desk functions. Only the owner changes an intent.
 * The serial media worker alone starts and retires the hardware path. */
#include "xiaotai/media_control.h"
#include "xiaotai/resource_lease.h"
#include "xiaotai/ui_contract.h"
#include <stddef.h>

typedef struct {
    uint32_t samples, holdoff, threshold;
    bool camera;
} live_watch_config_t;
typedef struct {
    uint64_t gen;
    live_watch_config_t config;
    xiaotai_media_local_status_t local;
    xiaotai_err_t error;
    bool playing;
} live_watch_status_t;

bool live_watch_owned_locked(void);
uint32_t live_watch_passive_mask_owner(void);
bool live_watch_defer_locked(uint64_t passive, bool incoming);
void live_watch_lease_owner(const xiaotai_lease_event_t *ev);
void live_watch_worker(void);
void live_watch_quiesced(void);
void live_watch_resume_owner(uint64_t passive, bool incoming);
void live_watch_reset_owner(void);
void live_watch_tick_owner(const live_watch_config_t *cfg, live_watch_status_t *status);
void live_watch_relinquish_owner(void);
bool live_observation_busy_locked(void);

#ifdef XT_LIVE_WAKE
/* Only score the microphone. There is no clip reader or prompt queue. */
void live_local_tick(void);
void live_wake_worker_done(void);
static inline bool live_sound_playback_owner(void) { return false; }
static inline bool live_sound_valid_owner(void) { return false; }
static inline bool live_sound_take_owner(uint8_t **wav, size_t *size)
{
    (void)wav;
    (void)size;
    return false;
}
static inline void live_sound_done_owner(xiaotai_err_t error) { (void)error; }
#else
void live_sound_submit_owner(const xiaotai_media_local_clip_t *clip);
void live_sound_done_owner(xiaotai_err_t error);
bool live_sound_playback_owner(void);
bool live_sound_take_owner(uint8_t **wav, size_t *size);
bool live_sound_valid_owner(void);
void live_sound_init_owner(bool monitor, bool speech, uint16_t cooldown);
void live_sound_reset_owner(void);
void live_sound_revoke_owner(void);
void live_sound_publish_owner(const live_watch_status_t *path, bool admitted);
void live_sound_tick_owner(bool admitted, live_watch_config_t *cfg);
void live_sound_control_owner(const xiaotai_ui_request_t *req);
xiaotai_err_t live_sound_check_locked(const xiaotai_ui_request_t *req);
void live_sound_options_locked(bool *request, bool *speech, uint16_t *cooldown);
#endif
