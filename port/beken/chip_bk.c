// SPDX-License-Identifier: MIT
/* Beken BK7258 unified chip capability discovery table (xiaotai/port/chip.h). */
#include "bus_internal.h"
#include "bus_bk.h"
#include "bk_internal.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/pcm.h"

#if !defined(XIAOTAI_BK_DEFAULT_CA_PEM) && !defined(XIAOTAI_BK_DISABLE_DEFAULT_CA)
#include "bk_default_ca_pem.h"
#endif

#define BK_CAP_VER(f) \
    XIAOTAI_##f##_API_VERSION_MAJOR, XIAOTAI_##f##_API_VERSION_MINOR, XIAOTAI_##f##_API_VERSION_PATCH

#define BK_CAP_META(id, f, bits) \
    {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_##id, BK_CAP_VER(f), (bits), 0U, 0U, NULL}

#define BK_CAP_OPS(id, f, bits, lim, table) \
    {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_##id, BK_CAP_VER(f), (bits), (lim), sizeof(table), &(table)}

#ifdef XIAOTAI_BK_DEFAULT_CA_PEM
#define BK_CAP_NETWORK_BITS (XIAOTAI_CHIP_NETWORK_WIFI | XIAOTAI_CHIP_NETWORK_TLS)
#else
#define BK_CAP_NETWORK_BITS (XIAOTAI_CHIP_NETWORK_WIFI)
#endif

static const xiaotai_chip_cap_t s_bk_caps[] = {
    BK_CAP_META(DISCOVERY, CHIP, 0U),
    BK_CAP_META(SYSTEM, SYSTEM, 0U),
    BK_CAP_META(NETWORK, NETWORK, BK_CAP_NETWORK_BITS),
    BK_CAP_META(STORAGE, STORAGE, XIAOTAI_CHIP_STORAGE_KV),
    BK_CAP_META(HTTP, HTTP, 0U),
    BK_CAP_META(MQTT, MQTT, 0U),
    BK_CAP_OPS(I2C, I2C, 0U, BUS_BYTES, bus_i2c),
    BK_CAP_OPS(SPI, SPI, 0U, BUS_BYTES, bus_spi),
    BK_CAP_OPS(GPIO, GPIO, XIAOTAI_GPIO_TASK | XIAOTAI_GPIO_VIRTUAL | XIAOTAI_GPIO_PULL, BUS_VIRTUAL, bus_gpio),
    BK_CAP_OPS(PWM, PWM, XIAOTAI_PWM_CONFIG, PWM_LIMIT, bus_pwm),
    BK_CAP_OPS(PCM, PCM, XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK, BK_PCM_LIMIT_BYTES, bk_pcm_ops),
    BK_CAP_OPS(DISPLAY, DISPLAY, XIAOTAI_DISPLAY_FULL | XIAOTAI_DISPLAY_REGION, BK_DISPLAY_LIMIT_BYTES, bk_display_ops),
    BK_CAP_OPS(CAMERA, CAMERA, XIAOTAI_CAMERA_CAPTURE, BK_CAMERA_LIMIT_BYTES, bk_camera_ops),
    BK_CAP_OPS(CODEC, CODEC, XIAOTAI_CODEC_AEC, BK_CODEC_LIMIT_BYTES, bk_codec_ops),
};

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    for (size_t i = 0U; i < sizeof(s_bk_caps) / sizeof(s_bk_caps[0]); ++i) {
        if (s_bk_caps[i].id == id) return &s_bk_caps[i];
    }
    return NULL;
}
