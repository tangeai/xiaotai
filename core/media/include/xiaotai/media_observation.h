// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

/* Values shared by control and the optional analyzer. No callable API. */
typedef enum {
    XIAOTAI_MEDIA_OK = 0,
    XIAOTAI_MEDIA_INVALID,     /* null, out of range or inconsistent configuration */
    XIAOTAI_MEDIA_STATE,       /* wrong phase or stale generation */
    XIAOTAI_MEDIA_BUSY,        /* resource occupied, retry later */
    XIAOTAI_MEDIA_UNSUPPORTED, /* missing capability or prompt */
    XIAOTAI_MEDIA_NO_MEMORY,
    XIAOTAI_MEDIA_IO,          /* device or codec failure */
    XIAOTAI_MEDIA_TIMEOUT      /* stop discarded pending playback */
} xiaotai_media_status_t;

/* Optional result of an assembly-selected local image analyzer, delivered
 * as a copied framework event during OBSERVE. No raw image, pointer, model
 * identity or action crosses this boundary. The camera worker has returned
 * the camera loan before analysis. At most one result per sampled frame.
 * No subscriber is required. A failed enqueue drops the result, never waits.
 *
 * [owner] Exact event size, version and bytes required. Copy before reading
 * an unaligned payload. Match the active nonzero generation, discard stale
 * or duplicate sequences and reset continuity after gaps, time regression
 * or a generation change. sequence starts at 1 and never wraps, including
 * across camera retries. sampled_ms uses the device monotonic clock.
 *
 * Scores and all coordinates are finite in [0,1]. Regions use the source
 * analysis image, top-left origin, x0 <= x1 and y0 <= y1. Count is zero
 * without REGIONS_READY. Unused rows, reserved and unknown flags are zero.
 * The selected analyzer defines the feature of interest. The owner decides
 * thresholds, interpretation, consent and notifications. */
#define XIAOTAI_EVENT_MEDIA_OBSERVATION "media.observation.v1"
#define XIAOTAI_MEDIA_OBSERVATION_VERSION 1U
#define XIAOTAI_MEDIA_REGION_MAX 12U
#define XIAOTAI_MEDIA_OBSERVATION_CONTINUOUS    1U
#define XIAOTAI_MEDIA_OBSERVATION_CHANGED       2U
#define XIAOTAI_MEDIA_OBSERVATION_PERIODIC      4U
#define XIAOTAI_MEDIA_OBSERVATION_REGIONS_READY 8U

typedef struct {
    float x0, y0, x1, y1, score;
} xiaotai_media_region_t;

typedef struct {
    uint64_t generation, sequence, sampled_ms;
    uint16_t version, bytes;
    uint32_t flags;
    float spatial, temporal;
    uint32_t count, reserved;
    xiaotai_media_region_t regions[XIAOTAI_MEDIA_REGION_MAX];
} xiaotai_media_observation_t;
