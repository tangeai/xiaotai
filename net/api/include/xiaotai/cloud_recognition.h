// SPDX-License-Identifier: MIT
#pragma once
/* Optional request-scoped operations on an authenticated cloud service.
 * The caller owns the request until all work and reads have finished. */
#include "xiaotai/cloud_service.h"
#include "xiaotai/port/mem.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xiaotai_cloud_recognition_request xiaotai_cloud_recognition_request;

typedef enum {
    XIAOTAI_RECOGNITION_CONFIG,
    XIAOTAI_RECOGNITION_SUBMIT,
    XIAOTAI_RECOGNITION_STATUS,
    XIAOTAI_RECOGNITION_SPEECH
} xiaotai_cloud_recognition_op;

typedef struct {
    uint32_t epoch, serial;
} xiaotai_cloud_recognition_id;

typedef struct {
    xiaotai_cloud_recognition_id id;
    xiaotai_cloud_recognition_op op;
    uint64_t config_revision;
    char request_id[65], item_id[65];
} xiaotai_cloud_recognition_query;

typedef enum {
    XIAOTAI_RECOGNITION_UNKNOWN,
    XIAOTAI_RECOGNITION_QUEUED,
    XIAOTAI_RECOGNITION_PROCESSING,
    XIAOTAI_RECOGNITION_SUCCEEDED,
    XIAOTAI_RECOGNITION_PARTIAL_FAILED,
    XIAOTAI_RECOGNITION_FAILED,
    XIAOTAI_RECOGNITION_CANCELLED
} xiaotai_cloud_recognition_state;

typedef enum {
    XIAOTAI_RECOGNITION_TEXT,
    XIAOTAI_RECOGNITION_AUDIO,
    XIAOTAI_RECOGNITION_TEXT_AUDIO
} xiaotai_cloud_recognition_mode;

typedef enum {
    XIAOTAI_RECOGNITION_SPEECH_UNKNOWN,
    XIAOTAI_RECOGNITION_SPEECH_PENDING,
    XIAOTAI_RECOGNITION_SPEECH_SYNTHESIZING,
    XIAOTAI_RECOGNITION_SPEECH_READY,
    XIAOTAI_RECOGNITION_SPEECH_FAILED,
    XIAOTAI_RECOGNITION_SPEECH_SKIPPED
} xiaotai_cloud_recognition_speech;

/* Copied values only. Transport diagnostics remain readable after a failed
 * execution. Unavailable counters and codes are zero. No item array here. */
typedef struct {
    xiaotai_cloud_recognition_id id;
    xiaotai_cloud_recognition_op op;
    xiaotai_err_t error;
    int http_status, service_code;
    size_t uploaded;
    bool started;
    /* CONFIG */
    bool effective_enabled, text_capable;
    uint64_t config_revision;
    uint32_t cap_samples, scheme_count;
    int64_t monthly_limit, used;
    /* SUBMIT or STATUS */
    uint64_t status_revision;
    xiaotai_cloud_recognition_state state;
    uint32_t result_count;
    bool terminal;
} xiaotai_cloud_recognition_info;

/** 纯函数，任意线程可在执行完成后分类，不发起重试，不读取会话。
 * @param result 本次执行返回值。
 * @param info 同次执行的只读摘要，仅借至返回，缺失时返回 UNKNOWN。
 * @return 成功为 OK。提交前竞争为 RETRYABLE，其他未启动提交及明确拒绝为
 * PERMANENT。已启动且提交结果不确定为 UNCONFIRMED，先查询原任务。
 * 查询或下载的资源缺失为 NOT_FOUND，暂时故障为 RETRYABLE，其他明确失败为
 * PERMANENT。分类不改变旧摘要布局或诊断字段。
 */
xiaotai_cloud_service_request_result xiaotai_cloud_recognition_classify(
    xiaotai_err_t result, const xiaotai_cloud_recognition_info *info);

typedef struct {
    uint64_t version;
    xiaotai_cloud_recognition_mode mode;
    char id[65], name[128];
} xiaotai_cloud_recognition_scheme;

/* Size limit for the complete response, not only its PCM data. */
#define XIAOTAI_RECOGNITION_WAV_BYTES_MAX 2097152u

typedef struct {
    xiaotai_cloud_recognition_scheme scheme;
    xiaotai_cloud_recognition_state state;
    xiaotai_cloud_recognition_speech speech;
    uint32_t order, label_count;
    /* Optional metadata. Zero means absent. Verify supplied values against
     * the downloaded file and its fmt chunk in the media layer. */
    uint32_t speech_bytes, speech_sample_rate, speech_channels;
    bool has_result, has_alarm, alarm;
    char item_id[65];
} xiaotai_cloud_recognition_result;

typedef enum {
    XIAOTAI_RECOGNITION_MESSAGE,        /* diagnostic for any operation */
    XIAOTAI_RECOGNITION_REASON,         /* CONFIG */
    XIAOTAI_RECOGNITION_TASK_ERROR,     /* SUBMIT or STATUS */
    XIAOTAI_RECOGNITION_SUMMARY,        /* remaining fields address one result */
    XIAOTAI_RECOGNITION_UNCERTAINTY,
    XIAOTAI_RECOGNITION_DETAILS,
    XIAOTAI_RECOGNITION_RESULT_ERROR,
    XIAOTAI_RECOGNITION_SPEECH_ERROR,
    XIAOTAI_RECOGNITION_LABEL
} xiaotai_cloud_recognition_text;

/* One owner serializes open with other session calls on a blocking worker.
 * Copies the query and the current authorization, never retains s. The detached
 * request can run independently of other session calls. Cancel, join and close
 * outstanding requests before logout, identity replacement or session destroy.
 * The owner publishes completion by value through the framework after execute.
 *
 * Both id fields are nonzero. Never reuse a pair across requests. Each key is
 * NUL-terminated in its array, with 1..64 ASCII letters, digits, '-' or '_'.
 * All operations except CONFIG require request_id. Only SPEECH uses item_id.
 * Only SUBMIT uses a nonzero config_revision. Zero unused fields. Required
 * null arguments and malformed values return INVALID_ARG. Unterminated keys
 * return INVALID_SIZE. No authorization returns INVALID_STATE. Creation
 * failure sets *out to NULL. Allocation failure returns NO_MEM. */
xiaotai_err_t xiaotai_cloud_recognition_open(xiaotai_cloud_service_session *s,
    const xiaotai_cloud_recognition_query *query, xiaotai_cloud_recognition_request **out);

/* One blocking invocation per request, never in a handler, callback or ISR.
 * timeout_ms is finite and positive. SUBMIT borrows mono PCM signed 16-bit
 * little endian, 16000 Hz, 32000..1920000 bytes, whole samples. Other calls
 * require NULL and zero. No buffer access after return, including timeout
 * or cancellation. TIMEOUT on deadline, INVALID_STATE on cancellation or
 * repeat execution, INVALID_RESPONSE on invalid server data. */
xiaotai_err_t xiaotai_cloud_recognition_execute(xiaotai_cloud_recognition_request *request,
    const void *pcm, size_t bytes, uint32_t timeout_ms);

/* Only these two calls may overlap execute. The owner protects the handle
 * until both callers and the worker are finished. Reject a stale id with
 * NOT_FOUND without changing the request. Progress counts PCM bytes only.
 * Cancel is idempotent, including before execution, and never releases PCM.
 * A completed result wins over late cancellation. */
xiaotai_err_t xiaotai_cloud_recognition_cancel(xiaotai_cloud_recognition_request *request,
    xiaotai_cloud_recognition_id id);
xiaotai_err_t xiaotai_cloud_recognition_progress(const xiaotai_cloud_recognition_request *request,
    xiaotai_cloud_recognition_id id, size_t *uploaded);

/* Owner only, after execute returns. INVALID_STATE before completion or
 * for an inapplicable view. All row and label indices are zero based.
 * NOT_FOUND for absent rows. On error, clear writable outputs, except
 * required capacity as specified below. No borrowed result pointers. */
xiaotai_err_t xiaotai_cloud_recognition_read(const xiaotai_cloud_recognition_request *request,
    xiaotai_cloud_recognition_info *out);
xiaotai_err_t xiaotai_cloud_recognition_scheme_at(const xiaotai_cloud_recognition_request *request,
    uint32_t index, xiaotai_cloud_recognition_scheme *out);
xiaotai_err_t xiaotai_cloud_recognition_result_at(const xiaotai_cloud_recognition_request *request,
    uint32_t index, xiaotai_cloud_recognition_result *out);
/* Use index 0 for non-result fields and label 0 except for LABEL. UTF-8
 * sizes include NUL. A short buffer or (NULL, 0) returns INVALID_SIZE and
 * *needed, with no partial text. Empty optional text needs one byte. */
xiaotai_err_t xiaotai_cloud_recognition_read_text(const xiaotai_cloud_recognition_request *request,
    xiaotai_cloud_recognition_text field, uint32_t index, uint32_t label,
    char *dst, size_t capacity, size_t *needed);
/* SPEECH only. Supply an empty destination (*wav == NULL). On success
 * ownership of the complete audio/wav response (RIFF/WAVE, at most 2 MiB)
 * transfers once from XIAOTAI_MEM_BULK. Format comes from the WAV fmt
 * chunk, not the upload settings. The service supplies PCM signed 16-bit
 * little endian, mono or stereo at 8000 through 48000 Hz. The media
 * layer must still validate the format, sample count and bounds before
 * playback. Release with xiaotai_mem_free. Failure changes neither output. */
xiaotai_err_t xiaotai_cloud_recognition_take_audio(xiaotai_cloud_recognition_request *request,
    uint8_t **wav, size_t *size);
/* Owner only, after excluding all other callers. BUSY during execution.
 * Otherwise erase authorization, release all untaken storage and set the
 * handle to NULL. Closing an already NULL handle succeeds. */
xiaotai_err_t xiaotai_cloud_recognition_close(xiaotai_cloud_recognition_request **request);

#ifdef __cplusplus
}
#endif
