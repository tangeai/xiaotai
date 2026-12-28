// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CAMERA_API_VERSION_MAJOR 1U
#define XIAOTAI_CAMERA_API_VERSION_MINOR 5U
#define XIAOTAI_CAMERA_API_VERSION_PATCH 0U

/* Select one advertised mode bit per stream. From 1.1, a capture endpoint
 * may accept XIAOTAI_FORMAT_NV12. Unsupported formats fail at open. */
#define XIAOTAI_CAMERA_CAPTURE 1U

typedef xiaotai_stream_ops_t xiaotai_camera_ops_t;

/* Optional 1.2 feature, never an open mode. Check minor, feature,
 * full ops_size and both callbacks first. Request the next independent
 * access unit on an open H.264 stream. A successful request is not a
 * promise about a particular frame. Query the actual live loan (0 or 1).
 * Non-H.264 streams return NOT_SUPPORTED. Errors leave output unchanged. */
#define XIAOTAI_CAMERA_KEYFRAME 2U

/* Optional 1.3 capture features, never modes. Each bit guarantees that
 * endpoint zero can encode H.264 at that visible width and height after
 * rotation. Config, loan metadata and encoded picture must agree. Report
 * only sizes known before open, with CAPTURE and KEYFRAME. A provider may
 * support several. Zero bits or minor < 3: no exact size guarantee. These
 * bits neither extend the operations table nor change raw capture. */
#define XIAOTAI_CAMERA_ENC_1280X720 4U
#define XIAOTAI_CAMERA_ENC_960X720  8U
#define XIAOTAI_CAMERA_ENC_720X960 16U

typedef struct {
    xiaotai_camera_ops_t stream;
    xiaotai_err_t (*request_keyframe)(xiaotai_stream_t *);
    xiaotai_err_t (*is_keyframe)(xiaotai_loan_t *, uint32_t *out);
} xiaotai_camera_control_ops_t;

/* Optional 1.4 feature, never a mode. Requires CAPTURE, the full extended
 * table and all four tail functions. KEYFRAME is independent. */
#define XIAOTAI_CAMERA_CSI_QUEUE 32U

#define XIAOTAI_CAMERA_KEEP 0U
#define XIAOTAI_CAMERA_OFF 1U
#define XIAOTAI_CAMERA_ON 2U
#define XIAOTAI_CAMERA_EXPOSURE_AUTO UINT32_MAX

typedef struct {
    uint32_t struct_size;
    uint32_t fps;          /* Exact integer frames/s, 1..1000000. */
    uint32_t buffers;      /* Requested maximum 1..4, zero selects 3. */
    uint32_t exposure_us;  /* KEEP, EXPOSURE_AUTO, or 1..floor(1000000/fps). */
    uint32_t flip;         /* Vertical: KEEP, OFF or ON. */
    uint32_t mirror;       /* Horizontal: KEEP, OFF or ON. */
} xiaotai_camera_csi_options_t;

typedef struct {
    uint32_t struct_size;
    uint32_t sequence;     /* Source frame number modulo 2^32. */
    uint32_t skipped;      /* Older valid frames returned during this acquire. */
    uint32_t errors;       /* Bad frames discarded since the previous delivery. */
    uint32_t buffers;      /* Actual number of slots granted. */
} xiaotai_camera_csi_info_t;

/* [any] Serialize per endpoint, including its loans. Only acquire(0),
 * csi_info and release are also [rt]: no allocation or control bus waits.
 * See docs/framework/chip-interface.md for validation order and draining.
 * Failed calls leave outputs unchanged. Base open keeps its old semantics. */
typedef struct {
    xiaotai_camera_control_ops_t base; /* Keep both KEYFRAME slots even if NULL. */
    /* Prepare before sensor identification. Unknown endpoint or controller:
     * NOT_FOUND. Known but unopened controller: INVALID_STATE. The caller
     * keeps it open until endpoint unbind, including between streams.
     * Zero sccb_hz selects 100000 Hz. Same idle binding is idempotent. */
    xiaotai_err_t (*prepare_csi)(uint32_t endpoint, uint32_t controller, uint32_t sccb_hz);
    /* Copy both configs and reserve an aligned, port-owned DMA pool.
     * CAPTURE, tightly packed YUV420_PAIRED, positive even dimensions.
     * Return a stopped stream so sensor setup can follow format selection. */
    xiaotai_err_t (*open_csi)(const xiaotai_stream_config_t *config,
                              const xiaotai_camera_csi_options_t *options,
                              xiaotai_stream_t **out, uint32_t *alignment);
    /* Apply explicit controls and start once. On start failure close the
     * stream. Use base.stream.acquire/release/close, never job cancellation.
     * One latest read-only loan. Only successful release ends access.
     * Failed close retains the handle for outstanding release and retry. */
    xiaotai_err_t (*start_csi)(xiaotai_stream_t *);
    /* Snapshot the live loan without consuming it or resetting counters. */
    xiaotai_err_t (*csi_info)(xiaotai_loan_t *, xiaotai_camera_csi_info_t *out);
} xiaotai_camera_csi_ops_t;

/* Optional 1.5 feature, never a mode. Requires CAPTURE, the full DVP table,
 * stream open/acquire/release/close and open_dvp. CSI_QUEUE and KEYFRAME
 * are independent. Keep their slots even when their functions are NULL. */
#define XIAOTAI_CAMERA_DVP_CAPTURE 64U

typedef struct {
    uint32_t struct_size;
    uint32_t controller;          /* Already open shared I2C controller for SCCB. */
    uint32_t xclk_hz;             /* Exact positive frequency, including external clocks. */
    uint32_t buffers;             /* Exact count 1..255, zero selects 2. */
    uint32_t sensor_id;           /* Nonzero 16-bit IDs form an allowlist. */
    uint32_t alternate_sensor_id; /* Both zero accept any valid ID. */
} xiaotai_camera_dvp_options_t;

typedef struct {
    xiaotai_camera_csi_ops_t base;
    /* [any] With power stable, copy both configs, initialize and start
     * tightly packed YUYV capture. The endpoint owns the pin/clock route
     * and borrows the controller under the port's shared bus lock.
     * Publish the stream, power-of-two byte alignment and actual sensor ID
     * together. Failure leaves all outputs intact, including on rollback.
     * Serialize per endpoint. Use base.base.stream for acquire/release/close.
     * [rt] only acquire(0) and release. One read-only loan until successful
     * release. Failed close stops admission but retains the handle for
     * release and retry. See docs/framework/chip-interface.md. */
    xiaotai_err_t (*open_dvp)(const xiaotai_stream_config_t *config,
                              const xiaotai_camera_dvp_options_t *options,
                              xiaotai_stream_t **out, uint32_t *alignment,
                              uint32_t *sensor_id);
} xiaotai_camera_dvp_ops_t;

#ifdef __cplusplus
}
#endif
