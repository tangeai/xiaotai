#ifndef XT_VIDEO_H
#define XT_VIDEO_H
#include <stdint.h>
/* All durations use a wrapping, monotonic microsecond clock. Use unsigned differences.
 * The returned encoded/decoded buffers are valid until the next call on the same codec.
 * All calls run on the single preview worker. */
typedef struct {
    uint32_t ticks,idle,worker,clock_hz;
    uint32_t sram_total,sram_free,sram_peak;
    uint32_t psram_total,psram_free,psram_peak;
} xt_load_t;
typedef struct {
    const uint8_t *data;
    uint32_t size;
    uint16_t w,h;
    uint32_t scale_us,encode_us,queue_us;
} xt_jpeg_t;
typedef struct {
    const uint16_t *pixels;
    uint16_t w,h;
    uint32_t decode_us,resize_us;
} xt_picture_t;
typedef struct {
    uint32_t finished_us,lcd_us;
    int error;
} xt_done_t;
typedef struct {
    uint32_t (*us)(void);
    void (*load)(xt_load_t *out);
    int (*open)(unsigned w,unsigned h,unsigned quality);
    int (*encode)(xt_jpeg_t *out);
    int (*decode)(const xt_jpeg_t *jpeg,xt_picture_t *out);
    void (*close)(void);
    /* Exactly one display transfer can be outstanding. No ownership of
     * camera buffers is handed to the LCD. Reclaim the surface with finish. */
    uint16_t *(*surface)(void);
    int (*submit)(void);
    int (*finish)(xt_done_t *out);
    /* Consume exactly the latest decoded picture, with exclusive buffer
     * ownership until finish. The caller must no longer access its pixels. */
    int (*submit_native)(const xt_picture_t *frame);
} xt_video_t;
#endif
