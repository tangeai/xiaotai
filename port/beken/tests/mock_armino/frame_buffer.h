// SPDX-License-Identifier: MIT
#pragma once
#include <components/bk_camera_ctlr_types.h>
#include <stdint.h>

frame_buffer_t *frame_buffer_encode_malloc(uint32_t size);
void frame_buffer_encode_free(frame_buffer_t *frame);
