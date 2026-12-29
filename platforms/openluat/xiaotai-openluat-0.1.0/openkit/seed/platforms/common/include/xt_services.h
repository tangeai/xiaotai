#ifndef XT_SERVICES_H
#define XT_SERVICES_H
#include <stdint.h>
#include "xt_video.h"
#include "xiaotai_board_camera.h"
#include "xiaotai_board_audio.h"
#define XT_ABI_V1 0x00010000u
/* Public API. Product code includes no chip- or RTOS-specific headers.
 * A frame is borrowed only between acquire() and release(). RGB565 is native
 * little-endian. Display operations consume the data before returning. */
typedef struct {
    uint32_t captured, delivered, lost, cam_errors;
    uint32_t rx_blocks, tx_blocks, peak, tone_level, rx_samples;
    uint32_t display_count, lcd_errors, sensor_id;
    uint32_t heap_free, heap_psram_free;
    uint32_t frame_start, frame_end;
} xt_counters_t;
typedef struct {
    uint32_t abi, bytes;
    void (*report)(const char *label,int32_t value);
    void (*sleep_ms)(uint32_t ms);
    uint32_t (*now_ms)(void);
    int (*display_init)(void);
    int (*display_rgb565)(int x,int y,int w,int h,const uint16_t *p);
    void (*counters)(xt_counters_t *out);
    const xiaotai_board_camera_adapter_t *camera;
    const xiaotai_board_audio_adapter_t *audio;
    int (*display_light)(int enabled);
    const xt_video_t *video;
    uint32_t video_bytes;
} xt_services_t;
typedef int (*xt_main_t)(const xt_services_t *);
#endif
