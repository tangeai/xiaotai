// SPDX-License-Identifier: MIT
#include "sound_results.h"
#include "xiaotai/port/mem.h"
#include <string.h>

static void forget(void *data, size_t n)
{
    volatile unsigned char *p = data;
    while (n--) *p++ = 0;
    xiaotai_mem_free(data);
}

void sound_free_bytes(sound_bytes_t *b)
{
    if (b && b->data) {
        forget(b->data, b->size);
        *b = (sound_bytes_t){0};
    }
}

static void free_string(char *s)
{
    if (s) forget(s, strlen(s));
}

void sound_free_rows(sound_rows_t *rows)
{
    if (!rows) return;
    for (unsigned i = 0; i < rows->count; i++) {
        sound_row_t *r = &rows->rows[i];
        free_string(r->summary);
        free_string(r->uncertainty);
        for (unsigned l = 0; l < SOUND_LABELS; l++) free_string(r->labels[l]);
    }
    forget(rows, sizeof *rows + rows->count * sizeof rows->rows[0]);
}

static xiaotai_err_t read_text(xiaotai_cloud_recognition_request *r, uint32_t index,
                               xiaotai_cloud_recognition_text field, unsigned label, char **s)
{
    size_t size = 0;
    xiaotai_err_t rc = xiaotai_cloud_recognition_read_text(r, field, index, label, NULL, 0, &size);
    if (rc != XIAOTAI_ERR_INVALID_SIZE || !size || size > XIAOTAI_UI_SOUND_TEXT_MAX + 1U)
        return rc ? rc : XIAOTAI_ERR_INVALID_RESPONSE;
    if (size == 1) return XIAOTAI_OK;
    *s = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, size);
    if (!*s) return XIAOTAI_ERR_NO_MEM;
    return xiaotai_cloud_recognition_read_text(r, field, index, label, *s, size, &size);
}

static uint8_t row_status(xiaotai_cloud_recognition_state state)
{
    switch (state) {
    case XIAOTAI_RECOGNITION_QUEUED:
    case XIAOTAI_RECOGNITION_PROCESSING:
        return XIAOTAI_UI_RESULT_PENDING;
    case XIAOTAI_RECOGNITION_SUCCEEDED:
        return XIAOTAI_UI_RESULT_READY;
    case XIAOTAI_RECOGNITION_CANCELLED:
        return XIAOTAI_UI_RESULT_EXPIRED;
    default:
        return XIAOTAI_UI_RESULT_FAILED;
    }
}

static uint8_t speech_status(xiaotai_cloud_recognition_speech state)
{
    switch (state) {
    case XIAOTAI_RECOGNITION_SPEECH_PENDING:
    case XIAOTAI_RECOGNITION_SPEECH_SYNTHESIZING:
        return XIAOTAI_UI_RESULT_PENDING;
    case XIAOTAI_RECOGNITION_SPEECH_READY:
        return XIAOTAI_UI_RESULT_READY;
    case XIAOTAI_RECOGNITION_SPEECH_FAILED:
        return XIAOTAI_UI_RESULT_FAILED;
    default:
        return XIAOTAI_UI_RESULT_UNAVAILABLE;
    }
}

static xiaotai_err_t read_row(xiaotai_cloud_recognition_request *r, unsigned index, sound_row_t *row)
{
    xiaotai_cloud_recognition_result x;
    xiaotai_err_t rc = xiaotai_cloud_recognition_result_at(r, index, &x);
    if (rc) return rc;
    if (x.label_count > SOUND_LABELS) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(row->item, x.item_id, sizeof row->item);
    row->view =
        (xiaotai_ui_sound_result_t){.has_result = x.has_result,
                                    .has_alarm = x.has_alarm,
                                    .alarm = x.has_alarm && x.alarm,
                                    .label_count = x.label_count,
                                    .speech_ready = x.speech == XIAOTAI_RECOGNITION_SPEECH_READY && x.item_id[0],
                                    .status = row_status(x.state),
                                    .speech_status = speech_status(x.speech)};
    memcpy(row->view.name, x.scheme.name, sizeof row->view.name);
    rc = read_text(r, index, XIAOTAI_RECOGNITION_SUMMARY, 0, &row->summary);
    if (!rc) rc = read_text(r, index, XIAOTAI_RECOGNITION_UNCERTAINTY, 0, &row->uncertainty);
    for (unsigned i = 0; !rc && i < x.label_count; i++)
        rc = read_text(r, index, XIAOTAI_RECOGNITION_LABEL, i, &row->labels[i]);
    return rc;
}

xiaotai_err_t sound_read_rows(xiaotai_cloud_recognition_request *r, uint32_t count, sound_rows_t **out)
{
    *out = NULL;
    if (!count) return XIAOTAI_OK;
    if (count > SOUND_ROWS) return XIAOTAI_ERR_INVALID_SIZE;
    sound_rows_t *rows = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *rows + count * sizeof rows->rows[0]);
    if (!rows) return XIAOTAI_ERR_NO_MEM;
    rows->count = count;
    for (uint32_t i = 0; i < count; i++) {
        xiaotai_err_t rc = read_row(r, i, &rows->rows[i]);
        if (rc) {
            sound_free_rows(rows);
            return rc;
        }
    }
    *out = rows;
    return XIAOTAI_OK;
}

xiaotai_err_t sound_copy_text(const sound_row_t *row, uint8_t field, uint8_t label, uint16_t offset,
                              xiaotai_ui_sound_text_t *out)
{
    if (field > XIAOTAI_UI_SOUND_LABEL || (field != XIAOTAI_UI_SOUND_LABEL && label)) return XIAOTAI_ERR_INVALID_ARG;
    if (field == XIAOTAI_UI_SOUND_LABEL && label >= row->view.label_count) return XIAOTAI_ERR_NOT_FOUND;
    const char *text = field == XIAOTAI_UI_SOUND_SUMMARY       ? row->summary
                       : field == XIAOTAI_UI_SOUND_UNCERTAINTY ? row->uncertainty
                                                               : row->labels[label];
    if (!text) text = "";
    size_t n = strlen(text);
    if (n > XIAOTAI_UI_SOUND_TEXT_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    if (offset > n) return XIAOTAI_ERR_NOT_FOUND;
    if ((text[offset] & 0xc0) == 0x80) return XIAOTAI_ERR_INVALID_ARG;
    size_t end = offset + sizeof out->text - 1;
    if (end > n) end = n;
    while (end > offset && (text[end] & 0xc0) == 0x80) end--;
    if (end == offset && offset < n) return XIAOTAI_ERR_INVALID_RESPONSE;
    *out = (xiaotai_ui_sound_text_t){.next = end < n ? (uint16_t)end : 0};
    memcpy(out->text, text + offset, end - offset);
    return XIAOTAI_OK;
}
