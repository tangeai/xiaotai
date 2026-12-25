// SPDX-License-Identifier: MIT
#pragma once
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
} XtAnalysisConfig;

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
} XtAnalysisResult;
typedef struct {
    char request_id[65],status[24];
    uint64_t status_revision;
    int terminal;
    char error[512];
    unsigned result_count;
    XtAnalysisResult results[8];
} XtAnalysisTask;
typedef enum { XT_ANALYSIS_CONFIG,XT_ANALYSIS_SUBMIT,XT_ANALYSIS_STATUS,XT_ANALYSIS_SPEECH } XtAnalysisOp;
typedef struct {
    XtAnalysisOp op;
    uint32_t epoch,serial;
    const void *data;
    size_t bytes;
    uint64_t revision;
    char request[65],item[65];
} XtAnalysisJob;
typedef struct {
    XtAnalysisOp op;
    uint32_t epoch,serial;
    int error,status,code;
    char message[512];
    bool started;
    size_t uploaded;
    XtAnalysisConfig config;
    XtAnalysisTask task;
    uint8_t *audio;
    size_t length;
} XtAnalysisEvent;
/* One operation at a time. Keep job.data alive until next() returns its
 * completion even after cancellation. Release each event. To take ownership
 * of an audio response, clear audio before release and use xiaotai_mem_free. */
int xt_analysis_submit(const XtAnalysisJob *job);
uint32_t xt_analysis_progress(void);
void xt_analysis_cancel(void);
XtAnalysisEvent *xt_analysis_next(void);
void xt_analysis_release(XtAnalysisEvent *event);

#ifdef __cplusplus
}
#endif
