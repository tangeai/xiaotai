// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
typedef enum {
    JPEG_ERR_OK = 0, JPEG_ERR_FAIL = -1, JPEG_ERR_NO_MEM = -2, JPEG_ERR_INVALID_PARAM = -4,
    JPEG_ERR_UNSUPPORT_FMT = -6, JPEG_ERR_UNSUPPORT_STD = -7
} jpeg_error_t;
enum { JPEG_PIXEL_FORMAT_YCbYCr = 1, JPEG_SUBSAMPLE_420, JPEG_ROTATE_0D };
void *jpeg_calloc_align(size_t, int);
void jpeg_free_align(void *);
