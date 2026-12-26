// SPDX-License-Identifier: MIT
#pragma once
/* Private to the owner and one blocking recognition worker. */
#include "xiaotai/cloud_recognition.h"
#include "xiaotai/ui_contract.h"

enum { SOUND_ROWS = 8, SOUND_LABELS = 16, SOUND_TASKS = 8 };
typedef struct {
    xiaotai_ui_sound_result_t view;
    char item[65];
    char *summary, *uncertainty, *labels[SOUND_LABELS];
} sound_row_t;
typedef struct {
    size_t count;
    sound_row_t rows[];
} sound_rows_t;

void sound_free_rows(sound_rows_t *rows);
xiaotai_err_t sound_read_rows(xiaotai_cloud_recognition_request *r, uint32_t count, sound_rows_t **out);
xiaotai_err_t sound_copy_text(const sound_row_t *row, uint8_t field, uint8_t label, uint16_t offset,
                              xiaotai_ui_sound_text_t *out);

typedef struct {
    uint8_t *data;
    size_t size;
} sound_bytes_t;
void sound_free_bytes(sound_bytes_t *b);

typedef struct {
    xiaotai_cloud_recognition_query query;
    xiaotai_cloud_recognition_info info;
    sound_rows_t *rows;
    sound_bytes_t pcm, wav;
    xiaotai_err_t rc;
    unsigned slot;
    bool canceled;
} sound_reply_t;
/* start moves PCM ownership only on success. take moves all detached
 * values out exactly once. The session outlives shutdown. */
xiaotai_err_t sound_worker_start(xiaotai_cloud_service_session *session,
                                 const xiaotai_cloud_recognition_query *query, unsigned slot, sound_bytes_t *pcm);
bool sound_worker_take(sound_reply_t *out);
void sound_worker_cancel(void);
void sound_worker_shutdown(void);
void sound_reply_dispose(sound_reply_t *reply);
