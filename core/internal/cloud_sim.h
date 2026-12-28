// SPDX-License-Identifier: MIT
#pragma once
/* Owner-only offline fixture shared by the desk sample and host replays.
 * Control uses the cloud event payloads. Encoded media never enters the bus. */
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/call.h"
#include "xiaotai/media.h"

typedef struct {
    uint64_t live, closing;
    xiaotai_event_fn_t receive;
    xiaotai_cloud_service_rtc_end_reason refuse;
    bool defer_frames;
    unsigned connects, polled, dropped, key_requests;
    unsigned count;
    uint8_t audio[3][XIAOTAI_MEDIA_NET_FRAME];
    void (*picture)(const xiaotai_call_video_t *);
} cloud_sim;

void call_use_sim(cloud_sim *sim);
void intercom_use_sim(cloud_sim *sim);
void sim_start(cloud_sim *sim, uint64_t gen, xiaotai_event_fn_t receive);
bool sim_end(cloud_sim *sim, uint64_t gen, xiaotai_cloud_service_rtc_end_reason reason);
bool sim_key(cloud_sim *sim);
