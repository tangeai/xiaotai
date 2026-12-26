// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_recognition.h"

/* One short-lived, worker-owned response. Allocate long text only for
 * populated fields. Do not copy maximum-size result arrays onto the stack. */
enum { REC_ROWS = 8, REC_LABELS = 16 };

typedef struct {
    xiaotai_cloud_recognition_result result;
    char *summary, *uncertainty, *details, *error, *speech_error;
    char *labels[REC_LABELS];
} RecRow;

typedef struct {
    xiaotai_cloud_recognition_info info;
    char message[512], reason[192], task_error[512];
    union {
        xiaotai_cloud_recognition_scheme scheme[REC_ROWS];
        RecRow row[REC_ROWS];
    } data;
    uint8_t *wav;
    size_t size;
} RecReply;

bool rec_key(const char *text);
int rec_parse_response(const char *data, size_t bytes, const char *device, const char *request_id, RecReply *reply);
void rec_dispose(RecReply *reply);
