// SPDX-License-Identifier: MIT
#pragma once
/* One MJPEG video frame (xiaotai/rtc_backend.h, XIAOTAI_RTC_VIDEO_MJPEG): a
 * whole JPEG picture, SOI (FF D8) first and EOI (FF D9) last. A camera that
 * hands on a cut or a run-together buffer makes a frame no peer can show; the
 * call refuses such a frame either way instead of carrying it. Plain C11, no
 * decoding: only the frame's ends are read. */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SOI and EOI: the smallest frame there is. */
#define XIAOTAI_MJPEG_MIN_SIZE 4U

typedef enum {
    XIAOTAI_MJPEG_OK = 0,
    XIAOTAI_MJPEG_EMPTY,   /* no data, or fewer than XIAOTAI_MJPEG_MIN_SIZE bytes */
    XIAOTAI_MJPEG_NO_SOI,  /* does not start with FF D8 */
    XIAOTAI_MJPEG_NO_EOI,  /* does not end with FF D9 */
} xiaotai_mjpeg_fault_t;

/* [any] What is wrong with the frame, XIAOTAI_MJPEG_OK when nothing. */
xiaotai_mjpeg_fault_t xiaotai_mjpeg_check(const uint8_t *data, size_t size);
/* [any] "ok", "empty", "no SOI", "no EOI". */
const char *xiaotai_mjpeg_fault_name(xiaotai_mjpeg_fault_t fault);

#ifdef __cplusplus
}
#endif
