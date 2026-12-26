// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/touch.h"
#include "xiaotai/port/codec.h"
#include <stdbool.h>
#include <stddef.h>

/* Maximum loan size across all supported modes of each stream. */
enum { XT_PCM_BYTES = 8192u, XT_AVC_BYTES = 2u * 1024u * 1024u };

extern const xiaotai_pcm_control_ops_t xt_linux_pcm_ops;
extern const xiaotai_camera_control_ops_t xt_linux_camera_ops;
extern const xiaotai_display_control_ops_t xt_linux_display_ops;
extern const xiaotai_touch_ops_t xt_linux_touch_ops;
enum { XT_COVER_LIMIT = 4096u * 4096u * 4u };
extern const xiaotai_codec_ops_t xt_linux_cover_ops;

/* A fixed slot per physical channel. The caller serializes a channel from
 * open to close. Each submitted buffer stays borrowed until wait/cancel. */
struct xiaotai_job { bool live; xiaotai_err_t result; uint32_t produced; };
struct xiaotai_loan { bool live; };
struct xiaotai_stream {
    xiaotai_stream_config_t config;
    bool closing;
    xiaotai_job_t job;
    xiaotai_loan_t loan;
};

static inline xiaotai_err_t xt_start(xiaotai_stream_t *s, const xiaotai_stream_config_t *cfg,
                                     xiaotai_stream_t **out, uint32_t *alignment, uint32_t align)
{
    *s = (xiaotai_stream_t){.config = *cfg};
    *alignment = align;
    *out = s;
    return XIAOTAI_OK;
}

static inline xiaotai_err_t xt_stop(xiaotai_stream_t *s)
{
    if (!s->config.mode) return XIAOTAI_ERR_INVALID_STATE;
    s->closing = true;
    return s->loan.live || s->job.live ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

static inline xiaotai_err_t xt_submit_check(xiaotai_stream_t *s, const uint8_t *input,
    const xiaotai_buffer_t *info, const uint8_t *ref, uint8_t *output, uint32_t capacity,
    xiaotai_job_t **job)
{
    if (!input || !info || ref || output || capacity || !job) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!s->config.mode || s->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (s->job.live) return XIAOTAI_ERR_BUSY;
    if (!info->bytes || info->bytes > info->capacity) return XIAOTAI_ERR_INVALID_SIZE;
    return XIAOTAI_OK;
}

static inline xiaotai_err_t xt_complete(xiaotai_stream_t *s, xiaotai_job_t **job,
                                        xiaotai_err_t result)
{
    s->job = (xiaotai_job_t){.live = true, .result = result};
    *job = &s->job;
    return XIAOTAI_OK;
}

static inline xiaotai_err_t xt_wait(xiaotai_job_t *job, uint32_t ms,
                                    xiaotai_err_t *result, uint32_t *produced)
{
    (void)ms;
    if (!job || !result || !produced) return XIAOTAI_ERR_INVALID_ARG;
    if (!job->live) return XIAOTAI_ERR_INVALID_STATE;
    *result = job->result;
    *produced = job->produced;
    job->live = false;
    return XIAOTAI_OK;
}

static inline xiaotai_err_t xt_cancel(xiaotai_job_t *job, uint32_t ms)
{
    xiaotai_err_t result;
    uint32_t produced;
    return xt_wait(job, ms, &result, &produced);
}
