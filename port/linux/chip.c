// SPDX-License-Identifier: MIT
/* The device module is attached once, before board discovery. The HAL sees
 * system-managed streams only, never the private driver or vendor handles. */
#include "chip_linux.h"
#include "stream_private.h"
#include "av_driver.h"
#if defined(XIAOTAI_PORT_TENSOR) && XIAOTAI_PORT_TENSOR
#include "tensor_driver.h"
#endif
#include "xiaotai/port/mqtt.h"

#define API(f) XIAOTAI_##f##_API_VERSION_MAJOR, XIAOTAI_##f##_API_VERSION_MINOR, XIAOTAI_##f##_API_VERSION_PATCH
#define STREAM(f, bits, bytes, table) \
    {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_##f, API(f), bits, bytes, sizeof(table), &table}

static const xiaotai_chip_cap_t capabilities[] = {
    {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_DISCOVERY, API(CHIP), 0, 0, 0, NULL},
    {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_SYSTEM, API(SYSTEM), 0, 0, 0, NULL},
    {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_NETWORK, API(NETWORK),
        XIAOTAI_CHIP_NETWORK_WIFI | XIAOTAI_CHIP_NETWORK_TLS, 0, 0, NULL},
    {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_STORAGE, API(STORAGE), XIAOTAI_CHIP_STORAGE_KV, 0, 0, NULL},
    {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_HTTP, API(HTTP), 0, 0, 0, NULL},
    {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_MQTT, API(MQTT), 0, 0, 0, NULL},
    STREAM(PCM, XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK | XIAOTAI_PCM_VOLUME |
                XIAOTAI_PCM_DISCARD | XIAOTAI_PCM_OBSERVATION | XIAOTAI_PCM_CAPTURE_UNPROCESSED,
                XT_PCM_BYTES, xt_linux_pcm_ops),
    STREAM(CAMERA, XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_KEYFRAME, XT_AVC_BYTES, xt_linux_camera_ops),
#if defined(XIAOTAI_PORT_COVER) && XIAOTAI_PORT_COVER
    STREAM(CODEC, XIAOTAI_CODEC_ROTATE90_COVER, XT_COVER_LIMIT, xt_linux_cover_ops),
#endif
#if defined(XIAOTAI_PORT_DISPLAY) && XIAOTAI_PORT_DISPLAY
    STREAM(DISPLAY, XIAOTAI_DISPLAY_REGION | XIAOTAI_DISPLAY_BACKLIGHT, UINT32_MAX, xt_linux_display_ops),
#endif
#if defined(XIAOTAI_PORT_TOUCH) && XIAOTAI_PORT_TOUCH
    STREAM(TOUCH, XIAOTAI_TOUCH_SINGLE, 1U, xt_linux_touch_ops),
#endif
};

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
#if defined(XIAOTAI_PORT_TENSOR) && XIAOTAI_PORT_TENSOR
    if (id == XIAOTAI_CHIP_TENSOR) return &xt_tensor_cap;
#endif
    if (id == XIAOTAI_CHIP_CAMERA) {
        /* The native wide encoder is never rotated. The second preset
         * has one fixed output orientation for this configuration. */
        static const xiaotai_chip_cap_t landscape =
            STREAM(CAMERA, XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_KEYFRAME |
                           XIAOTAI_CAMERA_ENC_1280X720 | XIAOTAI_CAMERA_ENC_960X720,
                   XT_AVC_BYTES, xt_linux_camera_ops);
        static const xiaotai_chip_cap_t portrait =
            STREAM(CAMERA, XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_KEYFRAME |
                           XIAOTAI_CAMERA_ENC_1280X720 | XIAOTAI_CAMERA_ENC_720X960,
                   XT_AVC_BYTES, xt_linux_camera_ops);
        const xt_av_ops_t *av = xt_port_av();
        int direction = av && av->video_portrait ? av->video_portrait() : -1;
        if (direction == 0) return &landscape;
        if (direction == 1) return &portrait;
    }
    for (size_t i = 0; i < sizeof(capabilities) / sizeof(capabilities[0]); ++i) {
        if (capabilities[i].id == id) return &capabilities[i];
    }
    return NULL;
}
