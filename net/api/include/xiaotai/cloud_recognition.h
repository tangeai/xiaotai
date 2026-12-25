// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_service.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Results are semantic values. The transport retains all authorization and
 * discovery data. No client handle or JSON ownership crosses this API. */
typedef struct {
    int valid, effective_enabled, text_capable;
    uint64_t revision;
    unsigned cap_samples, scheme_count;
    int64_t monthly_limit, used;
    char reason[192];
    struct { char id[65], name[128], output_mode[24]; uint64_t version; } schemes[8];
} xiaotai_cloud_recognition_config;

typedef struct {
    char item_id[65], scheme_id[65], scheme_name[128];
    unsigned order;
    uint64_t scheme_version;
    char output_mode[24], status[24], speech_status[24];
    int has_result, has_alarm, alarm, speech_ready;
    unsigned label_count;
    char labels[16][128];
    char summary[2048], uncertainty[2048], details[4096];
    char error[512], speech_error[512];
} xiaotai_cloud_recognition_result;

typedef struct {
    char request_id[65], status[24];
    uint64_t status_revision;
    int terminal;
    char error[512];
    unsigned result_count;
    const xiaotai_cloud_recognition_result *results; /* 0..8, borrowed until event release */
} xiaotai_cloud_recognition_task;

typedef enum {
    XIAOTAI_RECOGNITION_CONFIG,
    XIAOTAI_RECOGNITION_SUBMIT,
    XIAOTAI_RECOGNITION_STATUS,
    XIAOTAI_RECOGNITION_SPEECH,
} xiaotai_cloud_recognition_op;

typedef struct {
    xiaotai_cloud_recognition_op op;
    uint32_t epoch, serial;
    const void *data;
    size_t bytes;
    uint64_t revision;
    char request[65], item[65];
} xiaotai_cloud_recognition_job;

typedef struct {
    xiaotai_cloud_recognition_op op;
    uint32_t epoch, serial;
    xiaotai_err_t error;
    int status, code; /* HTTP status and service code, zero when absent */
    char message[512];
    bool started;
    size_t uploaded;
    xiaotai_cloud_recognition_config config;
    xiaotai_cloud_recognition_task task;
    uint8_t *audio;
    size_t length;
} xiaotai_cloud_recognition_event;
/* Optional audio recognition operations. The owner submits bounded, mono
 * 16 kHz PCM16 samples (32,000..1,920,000 bytes, whole samples). One
 * operation at a time. A nonzero return leaves all input with the caller.
 * A completion may contain a server error, cancellation or a stale result.
 * Always release before submitting the next operation or stopping the worker.
 * The service owns config, task results and audio until release.
 * Keep job.data alive until next() returns its completion, even after
 * cancellation. Submit returns XIAOTAI_ERR_BUSY for a pending job and
 * XIAOTAI_ERR_INVALID_ARG for invalid input. Poll returns NULL before the
 * event is ready or while borrowed. Progress counts uploaded audio bytes.
 * Config/status use the current epoch. For submit, status and speech,
 * request identifies the task. Speech also requires the item identifier.
 * Release each event on the same owner thread. To take ownership
 * of an audio response, clear audio before release and use xiaotai_mem_free. */
xiaotai_err_t xiaotai_cloud_recognition_submit(const xiaotai_cloud_recognition_job *job);
uint32_t xiaotai_cloud_recognition_progress(void);
void xiaotai_cloud_recognition_cancel(void);
xiaotai_cloud_recognition_event *xiaotai_cloud_recognition_next(void);
void xiaotai_cloud_recognition_release(xiaotai_cloud_recognition_event *event);

#ifdef __cplusplus
}
#endif
