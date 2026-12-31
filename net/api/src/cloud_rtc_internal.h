// SPDX-License-Identifier: MIT
#pragma once
/* Internal L4a coordination between cloud_rtc.c and live_pump.c.
 * Keeps the active cloud service session locked inside L4a without exposing
 * raw session pointers through net_api_live.h. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/cloud_media_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

bool cloud_rtc_live_is_owner_thread(void);
bool cloud_rtc_live_is_connected(uint64_t generation);
bool cloud_rtc_live_is_stopping(uint64_t generation);
/* Frame submission and terminal retirement belong to the same bridge. */
typedef struct {
    xiaotai_frame_sink_t submit;
    void (*retire_audio)(uint64_t generation);
} CloudLiveUplink;

xiaotai_err_t cloud_rtc_live_bind(uint64_t generation,
                                  const xiaotai_cloud_media_bridge_options *options,
                                  CloudLiveUplink *out_uplink);
void cloud_rtc_live_unbind(uint64_t generation);
void cloud_rtc_live_set_notify(void (*notify)(void));

#ifdef __cplusplus
}
#endif
