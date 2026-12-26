// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_recognition.h"

/* Opt in at assembly. Unselected targets need neither the parser nor
 * active HTTP cancellation in their minimum port contract. */
#if defined(XIAOTAI_CLOUD_RECOGNITION) && XIAOTAI_CLOUD_RECOGNITION
#include "xiaotai/port/mem.h"
#include "recognition_internal.h"
#include "xiaotai/json_view.h"
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef xiaotai_json_view_t Field;

static inline Field field(Field parent, const char *key)
{
    Field value = {0};
    xiaotai_json_view_get(&parent, key, &value);
    return value;
}

static inline bool equals(Field value, const char *text)
{
    return xiaotai_json_view_equals(&value, text);
}

static inline bool read_text(Field value, char *dst, size_t capacity)
{
    if (!dst || !capacity) return false;
    if (!xiaotai_json_view_string(&value, dst, capacity, NULL)) return dst[0] != 0;
    dst[0] = 0;
    return false;
}

static inline bool real_number(Field n, double *out)
{
    if (n.type != XIAOTAI_JSON_NUMBER || n.length >= 64) return false;
    char token[64];
    memcpy(token, n.text, n.length);
    token[n.length] = 0;
    char *end;
    *out = strtod(token, &end);
    return end == token + n.length && isfinite(*out);
}

static inline bool number(Field parent, const char *key, uint64_t *out)
{
    Field n = field(parent, key);
    int64_t value;
    if (!xiaotai_json_view_int(&n, &value)) {
        if (value < 0) return false;
        *out = (uint64_t)value;
        return true;
    }
    /* Accept integral JSON numbers in decimal or exponent notation. */
    double d;
    if (!real_number(n, &d) || d < 0 || d > XIAOTAI_JSON_INT_MAX || (double)(uint64_t)d != d) return false;
    *out = (uint64_t)d;
    return true;
}

static inline bool is_boolean(Field value)
{
    return value.type == XIAOTAI_JSON_TRUE || value.type == XIAOTAI_JSON_FALSE;
}

#define READ(dst, obj, key) read_text(field(obj, key), dst, sizeof(dst))
#define IS(obj, key, text) equals(field(obj, key), text)

/* Bound the work per object and the stack cost. A fingerprint match only
 * triggers a second walk: identity is always tested on the decoded key. */
static inline bool unique_keys(Field obj, unsigned limit)
{
    uint32_t hash[256];
    if (obj.type != XIAOTAI_JSON_OBJECT || limit > 256) return false;
    xiaotai_json_view_iter_t it;
    xiaotai_json_view_iter(&obj, &it);
    Field key, value;
    unsigned count = 0;
    while (xiaotai_json_view_next(&it, &key, &value)) {
        char name[256];
        if (count == limit || xiaotai_json_view_string(&key, name, sizeof(name), NULL)) return false;
        uint32_t h = 0;
        for (const unsigned char *p = (const unsigned char *)name; *p; ++p) h = 31u * h + *p;
        for (unsigned i = 0; i < count; ++i) {
            if (hash[i] != h) continue;
            xiaotai_json_view_iter_t scan;
            xiaotai_json_view_iter(&obj, &scan);
            for (unsigned j = 0; j < count; ++j) {
                Field seen;
                if (!xiaotai_json_view_next(&scan, &seen, &value) || equals(seen, name)) return false;
            }
            break;
        }
        hash[count++] = h;
    }
    return true;
}

#define REC_RATE 16000u
#define REC_CAP_MAX (60u * REC_RATE)
static void rec_erase(void *data, size_t bytes)
{
    volatile unsigned char *p = data;
    while (bytes--) *p++ = 0;
}
bool rec_key(const char *text)
{
    if (!text) return 0;
    size_t n = strlen(text);
    if (!n || n > 64) return 0;
    for (size_t i = 0; i < n; ++i)
        if (!((text[i] >= 'a' && text[i] <= 'z') || (text[i] >= 'A' && text[i] <= 'Z') ||
              (text[i] >= '0' && text[i] <= '9') || text[i] == '_' || text[i] == '-'))
            return 0;
    return 1;
}
static int utf8_span(const char *text, size_t size, size_t *characters)
{
    if (!text) return 0;
    const unsigned char *p = (const unsigned char *)text;
    size_t count = 0;
    const unsigned char *end = p + size;
    while (p < end) {
        unsigned more = 0;
        uint32_t code = 0, min = 0;
        if (*p < 0x80) {
            if ((*p < 32 && *p != '\n' && *p != '\t' && *p != '\r') || *p == 127) return 0;
            ++p;
            ++count;
            continue;
        }
        if (*p >= 0xc2 && *p <= 0xdf) {
            more = 1;
            code = *p & 31;
            min = 0x80;
        } else if (*p >= 0xe0 && *p <= 0xef) {
            more = 2;
            code = *p & 15;
            min = 0x800;
        } else if (*p >= 0xf0 && *p <= 0xf4) {
            more = 3;
            code = *p & 7;
            min = 0x10000;
        } else
            return 0;
        ++p;
        if ((size_t)(end - p) < more) return 0;
        for (unsigned i = 0; i < more; ++i, ++p) {
            if ((*p & 0xc0) != 0x80) return 0;
            code = (code << 6) | (*p & 63);
        }
        if (code < min || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) return 0;
        ++count;
    }
    if (characters) *characters = count;
    return 1;
}
/* Validate the full tree before extracting a task. Keep the same limits for
 * nested metadata as the service envelope, without a second body or DOM. */
static bool valid_value(Field v)
{
    if (v.type == XIAOTAI_JSON_NUMBER) {
        double d;
        return real_number(v, &d);
    }
    if (v.type != XIAOTAI_JSON_STRING) return true;
    if (xiaotai_json_view_string(&v, NULL, 0, NULL) != XIAOTAI_ERR_INVALID_SIZE) return false;
    /* The recognizer permits LF, CR and HT, but not other C0 controls. */
    for (size_t i = 1; i + 1 < v.length; ++i) {
        if (v.text[i] != '\\') continue;
        char esc = v.text[++i];
        if (esc == 'b' || esc == 'f') return false;
        if (esc == 'u') {
            char hex[5];
            memcpy(hex, v.text + i + 1, 4);
            hex[4] = 0;
            long code = strtol(hex, NULL, 16);
            if ((code < 32 && code != 9 && code != 10 && code != 13) || code == 127) return false;
            i += 4;
        }
    }
    return true;
}

static Field rec_json_parse(const char *data, size_t bytes, size_t maximum)
{
    Field root = {0};
    if (!data || !bytes || bytes > maximum || !utf8_span(data, bytes, NULL) ||
        xiaotai_json_view_parse(data, bytes, NULL, &root) || !unique_keys(root, 256))
        return (Field){0};
    unsigned depth = 1, nodes = 0, members[16] = {0};
    xiaotai_json_view_iter_t stack[16];
    xiaotai_json_view_iter(&root, &stack[0]);
    while (depth) {
        Field key = {0}, value;
        if (!xiaotai_json_view_next(&stack[depth - 1], &key, &value)) {
            --depth;
            continue;
        }
        if (++nodes > 8192 || ++members[depth - 1] > 256 || !valid_value(key) || !valid_value(value))
            return (Field){0};
        if (value.type == XIAOTAI_JSON_OBJECT || value.type == XIAOTAI_JSON_ARRAY) {
            if (depth == 16 || (value.type == XIAOTAI_JSON_OBJECT && !unique_keys(value, 256))) return (Field){0};
            members[depth] = 0;
            xiaotai_json_view_iter(&value, &stack[depth++]);
        }
    }
    return root;
}

static int array_size(Field a)
{
    if (a.type != XIAOTAI_JSON_ARRAY) return -1;
    xiaotai_json_view_iter_t it;
    xiaotai_json_view_iter(&a, &it);
    int count = 0;
    Field v;
    while (xiaotai_json_view_next(&it, NULL, &v)) ++count;
    return count;
}

/* Only used after checking the array's 8/16 item domain limit. */
static Field array_at(Field a, int index)
{
    xiaotai_json_view_iter_t it;
    xiaotai_json_view_iter(&a, &it);
    Field value;
    while (xiaotai_json_view_next(&it, NULL, &value))
        if (!index--) return value;
    return (Field){0};
}

static int text(char *out, size_t capacity, Field value, int required)
{
    if (!required && (!value.type || value.type == XIAOTAI_JSON_NULL)) {
        out[0] = 0;
        return 0;
    }
    if (value.type != XIAOTAI_JSON_STRING) return -EPROTO;
    return xiaotai_json_view_string(&value, out, capacity, NULL) ? -E2BIG : 0;
}

static int object_text(char *out, size_t capacity, Field value)
{
    if (!value.type || value.type == XIAOTAI_JSON_NULL) {
        out[0] = 0;
        return 0;
    }
    if (value.type == XIAOTAI_JSON_STRING) return text(out, capacity, value, 1);
    /* Copy opaque JSON metadata without retaining the response or copying
     * indentation. Preserve escaping and whitespace within quoted strings. */
    bool quoted = false, escape = false;
    size_t used = 0;
    for (size_t i = 0; i < value.length; ++i) {
        char c = value.text[i];
        if (!quoted && strchr(" \r\n\t", c)) continue;
        if (used + 1 >= capacity) return -E2BIG;
        out[used++] = c;
        if (escape)
            escape = false;
        else if (c == '\\')
            escape = true;
        else if (c == '"')
            quoted = !quoted;
    }
    out[used] = 0;
    return 0;
}

static int output_mode(Field src, xiaotai_cloud_recognition_mode *out)
{
    if (equals(src, "audio"))
        *out = XIAOTAI_RECOGNITION_AUDIO;
    else if (equals(src, "text"))
        *out = XIAOTAI_RECOGNITION_TEXT;
    else if (equals(src, "text_audio"))
        *out = XIAOTAI_RECOGNITION_TEXT_AUDIO;
    else
        return -EPROTO;
    return 0;
}

static int parse_config(Field data, RecReply *reply)
{
    xiaotai_cloud_recognition_info cfg = reply->info;
    uint64_t limit, used, bytes = 0;
    Field policy = field(data, "policy"), schemes = field(data, "schemes");
    Field chosen = field(policy, "schemes"), limits = field(data, "upload_limits");
    Field enabled = field(policy, "enabled"), allowed = field(policy, "allowed");
    Field effective = field(data, "effective_enabled");
    int count = array_size(chosen);
    if (!is_boolean(enabled) || !is_boolean(allowed) || !is_boolean(effective) ||
        !number(policy, "revision", &cfg.config_revision) || !cfg.config_revision ||
        !number(policy, "monthly_limit", &limit) || limit > 1000000 ||
        !number(field(data, "usage"), "used", &used) || used > INT64_MAX || count < 0 ||
        count != array_size(schemes))
        return -EPROTO;
    if (count > REC_ROWS) return -E2BIG;
    cfg.scheme_count = (uint32_t)count;
    cfg.monthly_limit = (int64_t)limit;
    cfg.used = (int64_t)used;
    bool disabled = false;
    for (int i = 0; i < count; ++i) {
        xiaotai_cloud_recognition_scheme *s = &reply->data.scheme[i];
        Field pick = array_at(chosen, i), detail = {0};
        if (!READ(s->id, pick, "scheme_id") || !rec_key(s->id) || !number(pick, "scheme_version", &s->version) ||
            !s->version)
            return -EPROTO;
        for (int j = 0; j < i; ++j)
            if (!strcmp(reply->data.scheme[j].id, s->id)) return -EPROTO;
        for (int j = 0; j < count; ++j) {
            Field item = array_at(schemes, j);
            if (IS(item, "scheme_id", s->id)) {
                if (detail.type) return -EPROTO;
                detail = item;
            }
        }
        uint64_t version;
        Field active = field(detail, "enabled");
        if (!number(detail, "scheme_version", &version) || version != s->version || !is_boolean(active) ||
            output_mode(field(detail, "output_mode"), &s->mode))
            return -EPROTO;
        int rc = text(s->name, sizeof(s->name), field(detail, "name"), 1);
        if (rc) return rc;
        if (active.type != XIAOTAI_JSON_TRUE) disabled = true;
        if (s->mode != XIAOTAI_RECOGNITION_AUDIO) cfg.text_capable = true;
    }
    cfg.effective_enabled = effective.type == XIAOTAI_JSON_TRUE;
    const char *reason = "";
    if (enabled.type != XIAOTAI_JSON_TRUE)
        reason = "disabled";
    else if (allowed.type != XIAOTAI_JSON_TRUE)
        reason = "denied";
    else if (!count)
        reason = "no_selection";
    else if (disabled)
        reason = "scheme_disabled";
    else if (used > limit || limit - used < (uint64_t)count)
        reason = "quota";
    else if (!cfg.effective_enabled)
        reason = "unavailable";
    if (cfg.effective_enabled && reason[0]) return -EPROTO;
    memcpy(reply->reason, reason, strlen(reason) + 1);
    double seconds;
    if (real_number(field(limits, "max_audio_seconds"), &seconds) && seconds > 0 &&
        number(limits, "max_file_bytes", &bytes) && bytes > 44) {
        uint64_t cap = seconds >= 60 ? REC_CAP_MAX : (uint64_t)(seconds * REC_RATE);
        uint64_t by_size = (bytes - 44) / 2u;
        cfg.cap_samples = (uint32_t)(cap < by_size ? cap : by_size);
    }
    reply->info = cfg;
    return 0;
}

static int state(Field src, xiaotai_cloud_recognition_state *out)
{
    static const char *const states[] = {"unknown",        "queued", "processing", "succeeded",
                                         "partial_failed", "failed", "cancelled"};
    for (size_t i = 0; i < sizeof(states) / sizeof(*states); ++i) {
        if (equals(src, states[i])) {
            *out = (xiaotai_cloud_recognition_state)i;
            return 0;
        }
    }
    return -EPROTO;
}

static int speech_state(Field src, xiaotai_cloud_recognition_speech *out)
{
    static const char *const states[] = {"unknown", "pending", "synthesizing", "ready", "failed", "skipped"};
    for (size_t i = 0; i < sizeof(states) / sizeof(*states); ++i) {
        if (equals(src, states[i])) {
            *out = (xiaotai_cloud_recognition_speech)i;
            return 0;
        }
    }
    return -EPROTO;
}

static void release_text(char *str)
{
    if (str) {
        rec_erase(str, strlen(str));
        xiaotai_mem_free(str);
    }
}

void rec_dispose(RecReply *reply)
{
    if (reply->info.op == XIAOTAI_RECOGNITION_SUBMIT || reply->info.op == XIAOTAI_RECOGNITION_STATUS) {
        /* Also reclaim a partially filled row on decode/allocation failure. */
        for (unsigned i = 0; i < REC_ROWS; ++i) {
            RecRow *row = &reply->data.row[i];
            release_text(row->summary);
            release_text(row->uncertainty);
            release_text(row->details);
            release_text(row->error);
            release_text(row->speech_error);
            for (unsigned j = 0; j < REC_LABELS; ++j) release_text(row->labels[j]);
        }
    }
    if (reply->wav) {
        rec_erase(reply->wav, reply->size);
        xiaotai_mem_free(reply->wav);
    }
    rec_erase(reply, sizeof(*reply));
}

enum { REC_TEXT_MAX = 4096 };

static int save_text(char **dst, Field src, char *scratch, size_t limit, bool required)
{
    if (limit > REC_TEXT_MAX) return -E2BIG;
    int rc = required ? text(scratch, limit, src, 1) : object_text(scratch, limit, src);
    if (rc || !scratch[0]) return rc;
    size_t n = strlen(scratch) + 1;
    *dst = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, n);
    if (!*dst) return -ENOMEM;
    memcpy(*dst, scratch, n);
    return 0;
}

static bool audio_field(Field obj, const char *name, uint32_t min, uint32_t max, uint32_t *out)
{
    Field v = field(obj, name);
    if (!v.type || v.type == XIAOTAI_JSON_NULL) return true;
    uint64_t value;
    if (!number(obj, name, &value) || value < min || value > max) return false;
    *out = (uint32_t)value;
    return true;
}

static int parse_row(RecRow *row, Field obj, char *scratch)
{
    xiaotai_cloud_recognition_result *item = &row->result;
    Field speech = field(obj, "speech"), result = field(obj, "result");
    uint64_t order;
    if (!READ(item->item_id, obj, "item_id") || !rec_key(item->item_id) ||
        !READ(item->scheme.id, obj, "scheme_id") || !rec_key(item->scheme.id) || !number(obj, "order", &order) ||
        !order || order > UINT32_MAX || !number(obj, "scheme_version", &item->scheme.version) ||
        !item->scheme.version ||
        output_mode(field(obj, "output_mode"), &item->scheme.mode) || state(field(obj, "status"), &item->state) ||
        speech_state(field(speech, "status"), &item->speech))
        return -EPROTO;
    Field format = field(speech, "format");
    if ((format.type && format.type != XIAOTAI_JSON_NULL && !equals(format, "wav")) ||
        !audio_field(speech, "sample_rate", 8000, 48000, &item->speech_sample_rate) ||
        !audio_field(speech, "bytes", 44, XIAOTAI_RECOGNITION_WAV_BYTES_MAX, &item->speech_bytes) ||
        !audio_field(speech, "channels", 1, 2, &item->speech_channels))
        return -EPROTO;
    item->order = (uint32_t)order;
    int rc = text(item->scheme.name, sizeof(item->scheme.name), field(obj, "scheme_name"), 0);
    if (!rc) rc = save_text(&row->error, field(obj, "error"), scratch, 512, false);
    if (!rc) rc = save_text(&row->speech_error, field(speech, "error"), scratch, 512, false);
    if (rc || !result.type || result.type == XIAOTAI_JSON_NULL) return rc;
    if (result.type != XIAOTAI_JSON_OBJECT || !is_boolean(field(result, "alarm"))) return -EPROTO;
    rc = save_text(&row->summary, field(result, "summary"), scratch, 2048, true);
    if (rc) return rc;
    size_t characters;
    if (row->summary && (!utf8_span(row->summary, strlen(row->summary), &characters) || characters > 500))
        return -E2BIG;
    item->has_result = item->has_alarm = true;
    item->alarm = field(result, "alarm").type == XIAOTAI_JSON_TRUE;
    Field labels = field(result, "labels"), details = field(result, "details");
    int count = array_size(labels);
    if (count < 0 || (details.type && details.type != XIAOTAI_JSON_NULL && details.type != XIAOTAI_JSON_OBJECT))
        return -EPROTO;
    if (count > REC_LABELS) return -E2BIG;
    item->label_count = (uint32_t)count;
    for (int j = 0; j < count; ++j) {
        rc = save_text(&row->labels[j], array_at(labels, j), scratch, 128, true);
        if (rc) return rc;
    }
    rc = save_text(&row->details, details, scratch, REC_TEXT_MAX, false);
    if (!rc) rc = save_text(&row->uncertainty, field(details, "uncertainty"), scratch, 2048, false);
    return rc;
}

static int parse_task(Field data, const char *device, const char *request_id, RecReply *reply)
{
    xiaotai_cloud_recognition_info info = reply->info;
    Field results = field(data, "results");
    int count = array_size(results);
    if (!IS(data, "device_id", device) || !IS(data, "request_id", request_id) ||
        state(field(data, "status"), &info.state) || !number(data, "status_revision", &info.status_revision) ||
        !info.status_revision || count < 0)
        return -EPROTO;
    info.terminal = info.state != XIAOTAI_RECOGNITION_QUEUED && info.state != XIAOTAI_RECOGNITION_PROCESSING;
    if (count > REC_ROWS || object_text(reply->task_error, sizeof(reply->task_error), field(data, "error")))
        return -E2BIG;
    int rc = 0;
    if (count) {
        char *scratch = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, REC_TEXT_MAX);
        if (!scratch) return -ENOMEM;
        RecRow *rows = reply->data.row;
        for (int i = 0; i < count && !rc; ++i) {
            rc = parse_row(&rows[i], array_at(results, i), scratch);
            if (rc) break;
            for (int j = 0; j < i; ++j) {
                if (rows[j].result.order == rows[i].result.order ||
                    !strcmp(rows[j].result.item_id, rows[i].result.item_id))
                    rc = -EPROTO;
            }
            for (int j = i; !rc && j && rows[j].result.order < rows[j - 1].result.order; --j) {
                RecRow tmp = rows[j];
                rows[j] = rows[j - 1];
                rows[j - 1] = tmp;
            }
        }
        rec_erase(scratch, REC_TEXT_MAX);
        xiaotai_mem_free(scratch);
    }
    if (!rc) {
        info.result_count = (uint32_t)count;
        reply->info = info;
    }
    return rc;
}

int rec_parse_response(const char *data, size_t bytes, const char *device, const char *request_id, RecReply *reply)
{
    Field root = rec_json_parse(data, bytes, 256u * 1024);
    uint64_t code;
    if (!root.type || !number(root, "code", &code) || code > INT_MAX) return -EPROTO;
    reply->info.service_code = (int)code;
    if (code != 200 || reply->info.http_status != 200) {
        (void)text(reply->message, sizeof(reply->message), field(root, "message"), 0);
        return -EPROTO;
    }
    Field payload = field(root, "data");
    if (payload.type != XIAOTAI_JSON_OBJECT) return -EPROTO;
    if (reply->info.op == XIAOTAI_RECOGNITION_CONFIG) return parse_config(payload, reply);
    return parse_task(payload, device, request_id, reply);
}
#endif
