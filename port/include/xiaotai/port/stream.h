// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_STREAM_API_VERSION_MAJOR 1U
#define XIAOTAI_STREAM_API_VERSION_MINOR 2U
#define XIAOTAI_STREAM_API_VERSION_PATCH 0U

/* Shared fixed v1 layouts. Each channel publishes its own ops and version.
 * See docs/framework/chip-interface.md for format and ownership rules. */
#define XIAOTAI_FORMAT_S16LE 1U
#define XIAOTAI_FORMAT_RGB565LE 2U
#define XIAOTAI_FORMAT_YUYV 3U
#define XIAOTAI_FORMAT_JPEG 4U
#define XIAOTAI_FORMAT_H264 5U
/* Optional v1.1 formats. Existing v1.0 layouts and format IDs are unchanged.
 * NV12 capture: even dimensions, Y followed by interleaved UV, both rows
 * padded to the same stride. XRGB8888 display: B, G, R, unused byte. */
#define XIAOTAI_FORMAT_NV12 6U
#define XIAOTAI_FORMAT_XRGB8888 7U
/* Optional v1.2 packed 8-bit 4:2:0. Each pair of rows repeats U Y Y on
 * the first row and V Y Y on the second, sharing chroma per 2x2 block. */
#define XIAOTAI_FORMAT_YUV420_PAIRED 8U

typedef struct xiaotai_stream xiaotai_stream_t;
typedef struct xiaotai_job xiaotai_job_t;
typedef struct xiaotai_loan xiaotai_loan_t;

typedef struct {
    uint32_t struct_size;
    uint32_t endpoint;
    uint32_t mode;
    uint32_t format;
    uint32_t width, height;
    uint32_t rate_hz, channels;
} xiaotai_stream_config_t;

typedef struct {
    uint32_t struct_size;
    uint32_t capacity;
    uint64_t timestamp_us;
    uint32_t bytes;
    uint32_t stride;
    uint32_t x, y, width, height;
} xiaotai_buffer_t;

typedef struct {
    xiaotai_err_t (*open)(const xiaotai_stream_config_t *, xiaotai_stream_t **out,
                          uint32_t *alignment);
    /* Input loan: only release ends access. */
    xiaotai_err_t (*acquire)(xiaotai_stream_t *, xiaotai_loan_t **loan,
                             const uint8_t **data, xiaotai_buffer_t *info, uint32_t timeout_ms);
    xiaotai_err_t (*release)(xiaotai_loan_t *);
    /* Output or transform: success lends payloads until wait or cancel succeeds. */
    xiaotai_err_t (*submit)(xiaotai_stream_t *, const uint8_t *input,
                            const xiaotai_buffer_t *info, const uint8_t *reference,
                            uint8_t *output, uint32_t capacity, xiaotai_job_t **job);
    xiaotai_err_t (*wait)(xiaotai_job_t *, uint32_t timeout_ms,
                          xiaotai_err_t *result, uint32_t *produced);
    xiaotai_err_t (*cancel)(xiaotai_job_t *, uint32_t timeout_ms);
    /* Stop admission, drain hardware and destroy only after all returns. */
    xiaotai_err_t (*close)(xiaotai_stream_t *, uint32_t timeout_ms);
} xiaotai_stream_ops_t;

#ifdef __cplusplus
}
#endif
