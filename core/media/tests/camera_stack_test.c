// SPDX-License-Identifier: MIT
/* Media worker stack placement regression test:
 *   - External-RAM platforms: media_camera uses 9216B BULK; media_input and
 *     media_output use 6144B BULK (releasing 12 KiB internal SRAM).
 *   - Internal-only platforms: all three media workers stay 6144B INTERNAL. */
#include "xiaotai/board_ops.h"
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static atomic_bool g_external_ram;
static atomic_uint g_cam_ext_spawns, g_cam_int_spawns;
static atomic_uint g_in_ext_spawns, g_in_int_spawns;
static atomic_uint g_out_ext_spawns, g_out_int_spawns;

bool __real_xiaotai_mem_has_external(void);
bool __wrap_xiaotai_mem_has_external(void) { return atomic_load(&g_external_ram); }

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    if (cfg && cfg->name) {
        const bool has_ext = atomic_load(&g_external_ram);
        const xiaotai_mem_kind_t expected_stack = has_ext ? XIAOTAI_MEM_BULK : XIAOTAI_MEM_INTERNAL;
        if (strcmp(cfg->name, "media_camera") == 0) {
            assert(cfg->core == 1 && cfg->priority == 5U);
            if (has_ext) {
                assert(cfg->stack_bytes == 9216U && cfg->stack == XIAOTAI_MEM_BULK);
                atomic_fetch_add(&g_cam_ext_spawns, 1U);
            } else {
                assert(cfg->stack_bytes == 6144U && cfg->stack == XIAOTAI_MEM_INTERNAL);
                atomic_fetch_add(&g_cam_int_spawns, 1U);
            }
        } else if (strcmp(cfg->name, "media_input") == 0) {
            assert(cfg->core == XIAOTAI_CORE_ANY && cfg->priority == 7U);
            assert(cfg->stack_bytes == 6144U && cfg->stack == expected_stack);
            atomic_fetch_add(has_ext ? &g_in_ext_spawns : &g_in_int_spawns, 1U);
        } else if (strcmp(cfg->name, "media_output") == 0) {
            assert(cfg->core == XIAOTAI_CORE_ANY && cfg->priority == 7U);
            assert(cfg->stack_bytes == 6144U && cfg->stack == expected_stack);
            atomic_fetch_add(has_ext ? &g_out_ext_spawns : &g_out_int_spawns, 1U);
        }
    }
    return __real_xiaotai_task_create(cfg, task);
}

static const uint8_t k_jpeg[] = {0xFF, 0xD8, 1, 2, 0xFF, 0xD9};

static xiaotai_err_t ok_part(void *p) { (void)p; return XIAOTAI_OK; }
static xiaotai_err_t mic_read(void *p, void *data, size_t cap, size_t *size)
{
    (void)p;
    memset(data, 0, cap);
    *size = cap;
    xiaotai_delay_ms(5);
    return XIAOTAI_OK;
}
static xiaotai_err_t spk_write(void *p, void *data, size_t size)
{
    (void)p;
    (void)data;
    (void)size;
    xiaotai_delay_ms(5);
    return XIAOTAI_OK;
}
static xiaotai_err_t spk_vol(void *p, uint8_t v) { (void)p; (void)v; return XIAOTAI_OK; }
static xiaotai_err_t cam_power(void *p, bool on) { (void)p; (void)on; return XIAOTAI_OK; }
static xiaotai_err_t cam_open(void *p, const xiaotai_camera_mode_t *m) { (void)p; (void)m; return XIAOTAI_OK; }
static xiaotai_err_t cam_borrow(void *p, xiaotai_camera_frame_t *f)
{
    (void)p;
    *f = (xiaotai_camera_frame_t){
        .data = k_jpeg, .size = sizeof k_jpeg, .width = 320, .height = 240, .rows = 240,
        .format = XIAOTAI_CAMERA_JPEG, .captured_us = xiaotai_time_us(),
    };
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_release(void *p, xiaotai_camera_frame_t *f) { (void)p; (void)f; return XIAOTAI_OK; }

static const xiaotai_audio_input_t *board_in(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_input_t mic = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16, .roles = {XIAOTAI_CHANNEL_MIC}},
        .info = {.read_timeout_ms = 50, .group = 1},
        .open = ok_part,
        .close = ok_part,
        .read = mic_read,
    };
    return i ? NULL : &mic;
}
static const xiaotai_audio_output_t *board_out(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_output_t spk = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 160, .group = 1, .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
        .open = ok_part,
        .close = ok_part,
        .write = spk_write,
        .set_volume = spk_vol,
    };
    return i ? NULL : &spk;
}
static const xiaotai_camera_t *board_cam(void *p, size_t i)
{
    (void)p;
    static const xiaotai_camera_t cam = {
        .desc = {.formats = XIAOTAI_CAMERA_JPEG, .max_width = 320, .max_height = 240},
        .set_power = cam_power,
        .open = cam_open,
        .close = ok_part,
        .borrow = cam_borrow,
        .release = cam_release,
    };
    return i ? NULL : &cam;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {
        .audio_input = board_in,
        .audio_output = board_out,
        .camera = board_cam,
    };
    return &board;
}

int main(void)
{
    assert(xiaotai_hal_init() == XIAOTAI_OK);
    const xiaotai_media_config_t cfg = {
        .capture = true, .transmit = true, .decode_audio = true, .playback = true, .video = XIAOTAI_VIDEO_MJPEG,
    };

    /* 1. External RAM present: media_camera -> 9216B BULK; audio tasks -> 6144B BULK. */
    atomic_store(&g_external_ram, true);
    assert(xiaotai_media_prepare(1, &cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(1) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_stop(1, 0) == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&g_cam_ext_spawns) == 1U && atomic_load(&g_cam_int_spawns) == 0U);
    assert(atomic_load(&g_in_ext_spawns) == 1U && atomic_load(&g_in_int_spawns) == 0U);
    assert(atomic_load(&g_out_ext_spawns) == 1U && atomic_load(&g_out_int_spawns) == 0U);

    /* 2. No external RAM: all three media tasks stay 6144B INTERNAL. */
    atomic_store(&g_external_ram, false);
    assert(xiaotai_media_prepare(2, &cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(2) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_stop(2, 0) == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&g_cam_ext_spawns) == 1U && atomic_load(&g_cam_int_spawns) == 1U);
    assert(atomic_load(&g_in_ext_spawns) == 1U && atomic_load(&g_in_int_spawns) == 1U);
    assert(atomic_load(&g_out_ext_spawns) == 1U && atomic_load(&g_out_int_spawns) == 1U);

    printf("core_media_camera_stack: PASS\n");
    return 0;
}
