// SPDX-License-Identifier: MIT
#include "bus_internal.h"
#ifdef BUS_DVP_CAPTURE
#include "dvp_internal.h"
#endif
#ifdef BUS_SPI_PANEL
#include "panel_internal.h"
#endif
#ifdef BUS_CSI_QUEUE
#include "csi_internal.h"
#endif
#if defined(BUS_CODEC_JPEG) || defined(BUS_CODEC_AEC) || defined(BUS_CODEC_H264)
#include "codec_internal.h"
#endif
#ifdef BUS_COPROCESSOR
#include "coprocessor_internal.h"
#endif
#ifdef BUS_CACHE
#include "cache_internal.h"
#endif
#include "xiaotai/port/mqtt.h"
#if defined(BUS_PCM) || defined(BUS_I2S)
#include "pcm_internal.h"
#endif
#if defined(BUS_CAMERA_DVP) || defined(BUS_CAMERA_CSI)
#include "streams_idf.h"
#endif
#ifdef BUS_HASH
#include "hash_internal.h"
#endif
#ifdef BUS_OTA
#include "xiaotai/port/ota.h"
extern const xiaotai_ota_observe_ops_t bus_ota;
#endif
#ifdef BUS_MIPI_DSI
#include "xiaotai/port/display.h"
#include "xiaotai/port/dsi.h"
extern const xiaotai_dsi_ops_t bus_dsi;
extern const xiaotai_display_ops_t bus_display;
#define BUS_DSI_MAX_PARAMS 64U
#define BUS_DISPLAY_MAX_BYTES (1280U * 800U * 2U)
#endif
#define VERSION(f)                                                                                      \
    XIAOTAI_##f##_API_VERSION_MAJOR, XIAOTAI_##f##_API_VERSION_MINOR, XIAOTAI_##f##_API_VERSION_PATCH
#define META(id, f, bits) {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_##id, VERSION(f), bits, 0, 0, NULL}
#define BUS(f, bits, max, table)                                                                        \
    {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_##f, VERSION(f), bits, max, sizeof(table), &table}
static const xiaotai_chip_cap_t caps[] = {
    META(DISCOVERY, CHIP, 0),
    META(SYSTEM, SYSTEM, 0),
#ifdef BUS_WIFI
    META(NETWORK, NETWORK, XIAOTAI_CHIP_NETWORK_TLS | XIAOTAI_CHIP_NETWORK_WIFI),
#else
    META(NETWORK, NETWORK, XIAOTAI_CHIP_NETWORK_TLS),
#endif
    META(STORAGE, STORAGE, XIAOTAI_CHIP_STORAGE_KV),
    META(HTTP, HTTP, 0),
#if !defined(ESP_PLATFORM) || defined(BUS_NATIVE_MQTT)
    META(MQTT, MQTT, 0),
#endif
    BUS(KV_RO, 0, BUS_KV_RO_LIMIT, bus_kv_ro),
#ifdef BUS_HASH
    BUS(HASH, XIAOTAI_HASH_SHA256, HASH_UPDATE_LIMIT, bus_hash),
#endif
#if defined(BUS_DVP_CAPTURE) && defined(BUS_CSI_QUEUE)
    BUS(CAMERA, XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_DVP_CAPTURE | XIAOTAI_CAMERA_CSI_QUEUE,
        DVP_LIMIT, bus_camera_dvp),
#elif defined(BUS_DVP_CAPTURE)
    BUS(CAMERA, XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_DVP_CAPTURE, DVP_LIMIT, bus_camera_dvp),
#elif defined(BUS_CSI_QUEUE)
    BUS(CAMERA, XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_CSI_QUEUE, CSI_LIMIT, bus_camera_csi),
#elif defined(BUS_CAMERA_DVP) || defined(BUS_CAMERA_CSI)
    BUS(CAMERA, XIAOTAI_CAMERA_CAPTURE, IDF_CAMERA_LIMIT, bus_camera),
#endif
#ifdef BUS_I2C_SHARED
    BUS(I2C, XIAOTAI_I2C_SHARED, BUS_BYTES, bus_i2c_shared),
#else
    BUS(I2C, 0, BUS_BYTES, bus_i2c),
#endif
#ifdef BUS_SPI_PANEL
    BUS(SPI, XIAOTAI_SPI_PANEL, BUS_BYTES, bus_panel),
#else
    BUS(SPI, 0, BUS_BYTES, bus_spi),
#endif
    BUS(GPIO, XIAOTAI_GPIO_TASK | XIAOTAI_GPIO_VIRTUAL | XIAOTAI_GPIO_PULL, BUS_VIRTUAL, bus_gpio),
    BUS(PWM, XIAOTAI_PWM_CONFIG, PWM_LIMIT, bus_pwm),
#ifdef BUS_OTA
    BUS(OTA, XIAOTAI_OTA_ROLLBACK | XIAOTAI_OTA_SLOT_BYTES | XIAOTAI_OTA_OBSERVE, 4096U, bus_ota),
#endif
#ifdef BUS_MIPI_DSI
    BUS(DSI, 0, BUS_DSI_MAX_PARAMS, bus_dsi),
    BUS(DISPLAY, XIAOTAI_DISPLAY_FULL | XIAOTAI_DISPLAY_REGION, BUS_DISPLAY_MAX_BYTES, bus_display),
#endif
};
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
#if defined(BUS_PCM) || defined(BUS_I2S)
    if (id == XIAOTAI_CHIP_PCM) return pcm_query();
#endif
#if defined(BUS_CODEC_JPEG) || defined(BUS_CODEC_AEC) || defined(BUS_CODEC_H264)
    if (id == XIAOTAI_CHIP_CODEC) return codec_query();
#endif
#ifdef BUS_CACHE
    if (id == XIAOTAI_CHIP_CACHE) return bus_cache_query();
#endif
#ifdef BUS_COPROCESSOR
    if (id == XIAOTAI_CHIP_COPROCESSOR) return bus_coprocessor_query();
#endif
    for (uint32_t i = 0; i < sizeof(caps) / sizeof(*caps); ++i)
        if (caps[i].id == id)
            return &caps[i];
    return NULL;
}
