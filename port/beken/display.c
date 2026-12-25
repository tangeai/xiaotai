// SPDX-License-Identifier: MIT
/* Beken BK7258 display stream channel (XIAOTAI_CHIP_DISPLAY).
 *
 * Supports both single-panel SPI/QSPI1 (endpoint 0, e.g. ST7789V2 on lckfb)
 * and dual QSPI eye channels (endpoint 0 = QSPI1, endpoint 1 = QSPI0, e.g.
 * GC9D01 on mgkfb), delivering RGB565LE FULL and REGION transfers with
 * overflow-safe geometry checks and full stride support. */
#include "xiaotai/port/display.h"
#include "bus_bk.h"
#include "bk_internal.h"

#include <driver/lcd_spi.h>
#include <driver/lcd_types.h>
#include <driver/qspi.h>
#include <string.h>
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define BK_DISPLAY_MAX_ENDPOINTS 2U

typedef struct {
    bool configured;
    bool open;
    xiaotai_bk_display_route_t route;
} bk_display_ep_t;

struct xiaotai_job {
    struct xiaotai_stream *stream;
    xiaotai_err_t result;
    bool active;
};

struct xiaotai_stream {
    uint32_t endpoint;
    uint32_t bus_id;
    uint32_t mode;
    uint32_t width;
    uint32_t height;
    uint8_t *pack_buf;
    size_t pack_cap;
    bool closing;
    struct xiaotai_job job_slot;
};

static bk_display_ep_t s_eps[BK_DISPLAY_MAX_ENDPOINTS] = {
    {
        .configured = true,
        .route = {.bus_id = 1U, .dc_pin = 5, .reset_pin = 12, .te_pin = -1, .clock_hz = 64000000U},
    },
    {
        .configured = true,
        .route = {.bus_id = 0U, .dc_pin = 7, .reset_pin = 6, .te_pin = -1, .clock_hz = 40000000U},
    },
};

xiaotai_err_t xiaotai_bk_display_set_route(uint32_t endpoint, const xiaotai_bk_display_route_t *route)
{
    if (endpoint >= BK_DISPLAY_MAX_ENDPOINTS || !route) return XIAOTAI_ERR_INVALID_ARG;
    if (s_eps[endpoint].open) return XIAOTAI_ERR_BUSY;
    s_eps[endpoint].route = *route;
    s_eps[endpoint].configured = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_open(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                               uint32_t *alignment)
{
    if (!cfg || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cfg->endpoint >= BK_DISPLAY_MAX_ENDPOINTS || !s_eps[cfg->endpoint].configured) {
        return XIAOTAI_ERR_NOT_FOUND;
    }
    if (cfg->mode != XIAOTAI_DISPLAY_FULL && cfg->mode != XIAOTAI_DISPLAY_REGION) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    if (cfg->format != XIAOTAI_FORMAT_RGB565LE) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cfg->width == 0U || cfg->height == 0U || cfg->rate_hz != 0U || cfg->channels != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if ((uint64_t)cfg->width * (uint64_t)cfg->height * 2ULL > BK_DISPLAY_LIMIT_BYTES) {
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    if (s_eps[cfg->endpoint].open) return XIAOTAI_ERR_BUSY;

    struct xiaotai_stream *s =
        (struct xiaotai_stream *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*s));
    if (!s) return XIAOTAI_ERR_NO_MEM;

    const bk_err_t qrc = bk_qspi_driver_init();
    if (qrc != BK_OK) {
        xiaotai_mem_free(s);
        return bk_err_to_xiaotai(qrc);
    }

    s->endpoint = cfg->endpoint;
    s->bus_id = s_eps[cfg->endpoint].route.bus_id;
    s->mode = cfg->mode;
    s->width = cfg->width;
    s->height = cfg->height;
    s_eps[cfg->endpoint].open = true;

    *alignment = 4U;
    *out = s;
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_submit(xiaotai_stream_t *stream, const uint8_t *input,
                                 const xiaotai_buffer_t *info, const uint8_t *reference,
                                 uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    if (!stream || !input || !info || !job || reference != NULL || output != NULL || capacity != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (stream->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (stream->job_slot.active) return XIAOTAI_ERR_BUSY;

    /* Overflow-safe 64-bit coordinate and rectangle bounds checks. */
    if (info->width == 0U || info->height == 0U ||
        (uint64_t)info->x + (uint64_t)info->width > (uint64_t)stream->width ||
        (uint64_t)info->y + (uint64_t)info->height > (uint64_t)stream->height) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (stream->mode == XIAOTAI_DISPLAY_FULL &&
        (info->x != 0U || info->y != 0U || info->width != stream->width || info->height != stream->height)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }

    const uint64_t row_bytes = (uint64_t)info->width * 2ULL;
    const uint64_t stride = info->stride != 0U ? (uint64_t)info->stride : row_bytes;
    if (stride < row_bytes) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const uint64_t packed_bytes = row_bytes * (uint64_t)info->height;
    const uint64_t min_src_bytes =
        ((uint64_t)info->height - 1ULL) * stride + row_bytes;
    if (packed_bytes == 0ULL || packed_bytes > BK_DISPLAY_LIMIT_BYTES ||
        info->bytes == 0U || (uint64_t)info->bytes < min_src_bytes ||
        info->bytes > info->capacity || info->capacity > BK_DISPLAY_LIMIT_BYTES) {
        return XIAOTAI_ERR_INVALID_SIZE;
    }

    uint8_t *tx_pixels = (uint8_t *)input;
    if (stride > row_bytes) {
        if (stream->pack_cap < (size_t)packed_bytes) {
            uint8_t *next = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_DMA, (size_t)packed_bytes);
            if (!next) return XIAOTAI_ERR_NO_MEM;
            xiaotai_mem_free(stream->pack_buf);
            stream->pack_buf = next;
            stream->pack_cap = (size_t)packed_bytes;
        }
        for (uint32_t row = 0U; row < info->height; ++row) {
            memcpy(stream->pack_buf + (size_t)row * (size_t)row_bytes,
                   input + (size_t)row * (size_t)stride,
                   (size_t)row_bytes);
        }
        tx_pixels = stream->pack_buf;
    }

    bk_err_t rc;
    if (stream->mode == XIAOTAI_DISPLAY_REGION) {
        lcd_display_area_t area = {
            .x_start = (uint16_t)info->x,
            .y_start = (uint16_t)info->y,
            .x_end = (uint16_t)(info->x + info->width - 1U),
            .y_end = (uint16_t)(info->y + info->height - 1U),
        };
        rc = bk_lcd_spi_partial_display((uint8_t)stream->bus_id, &area, tx_pixels);
    } else {
        rc = bk_lcd_spi_frame_display((uint8_t)stream->bus_id, tx_pixels, (uint32_t)packed_bytes);
    }
#if defined(CONFIG_LCD_SPI_REFRESH_WITH_QSPI_MAPPING_MODE) && CONFIG_LCD_SPI_REFRESH_WITH_QSPI_MAPPING_MODE
    if (rc == BK_OK) {
        rc = bk_lcd_spi_wait_display_complete((qspi_id_t)stream->bus_id);
    }
#endif

    stream->job_slot = (struct xiaotai_job){
        .stream = stream,
        .result = bk_err_to_xiaotai(rc),
        .active = true,
    };
    *job = &stream->job_slot;
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_wait(xiaotai_job_t *job, uint32_t timeout_ms,
                               xiaotai_err_t *result, uint32_t *produced)
{
    (void)timeout_ms;
    if (!job || !job->stream || !result || !produced) return XIAOTAI_ERR_INVALID_ARG;
    if (!job->active) return XIAOTAI_ERR_INVALID_STATE;
    *result = job->result;
    *produced = 0U;
    job->active = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_cancel(xiaotai_job_t *job, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (!job || !job->stream) return XIAOTAI_ERR_INVALID_ARG;
    if (!job->active) return XIAOTAI_ERR_INVALID_STATE;
    job->active = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_close(xiaotai_stream_t *stream, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (!stream) return XIAOTAI_ERR_INVALID_ARG;
    stream->closing = true;
    if (stream->job_slot.active) return XIAOTAI_ERR_BUSY;
    s_eps[stream->endpoint].open = false;
    xiaotai_mem_free(stream->pack_buf);
    stream->pack_buf = NULL;
    stream->pack_cap = 0U;
    xiaotai_mem_free(stream);
    return XIAOTAI_OK;
}

const xiaotai_stream_ops_t bk_display_ops = {
    .open = disp_open,
    .acquire = NULL,
    .release = NULL,
    .submit = disp_submit,
    .wait = disp_wait,
    .cancel = disp_cancel,
    .close = disp_close,
};
