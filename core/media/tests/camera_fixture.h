// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/board_ops.h"
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>

extern unsigned borrowed, returned, powered, opened, closed;
extern bool fail_open, terminal_open;
extern atomic_bool fail_close, fail_release;
extern const uint8_t jpeg[6];
xiaotai_frame_result_t poll_video(uint64_t g, xiaotai_frame_sink_t sink);
extern xiaotai_camera_desc_t camera_desc;
extern void (*on_camera_borrow)(void);
extern void (*on_camera_release)(void);
extern xiaotai_err_t (*on_camera_fill)(xiaotai_camera_frame_t *frame);
#ifdef CAMERA_TEST_CLOCK
extern bool use_camera_clock;
#endif
