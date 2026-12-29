/* Product media contracts. Keep this file independent of the BSP and UI.
 * Air780EHV V1.4, camera on the left. Keep the sensor transform common.
 * VIEW's clockwise quarter-turn is client metadata only, just as on HM.
 * Neither WeChat nor device calls should inherit the web player rotation. */
#pragma once
#include "tirtc_runtime.h"
#include "tirtc_video_format.h"

#define AIR_CAM_ANGLE 180u
#define AIR_STREAM_ROTATION "90"
#define AIR_DEV_VIDEO_STREAM 11
#define AIR_WEB_VIDEO_STREAM 11
#define AIR_WX_VIDEO_STREAM 1
#define AIR_WEB_VIDEO_TEXT TIRTC_VIDEO_STRINGIFY(AIR_WEB_VIDEO_STREAM)

/* Square applies to the WeChat leg only. The camera and other products
 * stay 320x240. Downlink SOF geometry may differ from this advertisement. */
#define AIR_WX_DOWN_W 192
#define AIR_WX_DOWN_H 192
#define AIR_WX_VIEW_SIDE 288
_Static_assert(AIR_WX_DOWN_W==TIRTC_F9_WX_SQUARE_SIZE &&
               AIR_WX_DOWN_H==TIRTC_F9_WX_SQUARE_SIZE,"HM camera contract");

static inline uint8_t air_video_stream(demo_tirtc_owner_e owner)
{
    switch (owner) {
    case DEMO_TIRTC_OWNER_WECHAT: return AIR_WX_VIDEO_STREAM;
    case DEMO_TIRTC_OWNER_DEV_CHAT: return AIR_DEV_VIDEO_STREAM;
    case DEMO_TIRTC_OWNER_LIVE: return AIR_WEB_VIDEO_STREAM;
    default: return 0;
    }
}

/* Web viewing has no downlink video. Only calls consume JPEG input. */
static inline bool air_video_can_receive(demo_tirtc_owner_e owner, uint8_t stream)
{
    return (owner == DEMO_TIRTC_OWNER_WECHAT || owner == DEMO_TIRTC_OWNER_DEV_CHAT)
        && air_video_stream(owner) == stream;
}

static inline unsigned air_target_fps(demo_tirtc_owner_e owner)
{
    if (owner == DEMO_TIRTC_OWNER_WECHAT) return TIRTC_F9_WX_TX_FPS;
    if (owner == DEMO_TIRTC_OWNER_DEV_CHAT) return TIRTC_F9_DEVICE_TX_FPS;
    return TIRTC_VIDEO_TARGET_FPS;
}
