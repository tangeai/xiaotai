// SPDX-License-Identifier: MIT
#pragma once
/* Private to the RTC owner. Store accepted IDs until this generation is
 * collected, even after the corresponding response has been delivered. */
#include "cloud_internal.h"
#include "xiaotai/json.h"

typedef xiaotai_cloud_service_rtc_signal Signal;
typedef xiaotai_cloud_service_rtc_request Action;
#if XIAOTAI_FEATURE_ROOM
typedef struct {
    uint32_t request, wire;
} Correlation;

typedef struct {
    Correlation *items;
    size_t count, capacity;
    uint32_t sequence, joining;
} Requests;

static xiaotai_err_t reserve_request(Requests *set, uint32_t id)
{
    if (set->sequence == UINT32_MAX) return XIAOTAI_ERR_NO_MEM;
    if (set->count == set->capacity) {
        if (set->capacity > SIZE_MAX / sizeof(Correlation) / 2) return XIAOTAI_ERR_NO_MEM;
        size_t capacity = set->capacity ? set->capacity * 2 : 16;
        Correlation *items = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, capacity * sizeof *items);
        if (!items) return XIAOTAI_ERR_NO_MEM;
        if (set->count) memcpy(items, set->items, set->count * sizeof *items);
        xiaotai_mem_free(set->items);
        set->items = items;
        set->capacity = capacity;
    }
    set->items[set->count++] = (Correlation){id, ++set->sequence};
    return XIAOTAI_OK;
}
#endif

#if XIAOTAI_FEATURE_ROOM || CLOUD_DEVICE_CALL
static bool read_room(const xiaotai_json_doc_t *doc, int index, char room[64])
{
    size_t n;
    return !xiaotai_json_string(doc, index, room, 64, &n) && n && n == strlen(room);
}
#endif

#if XIAOTAI_FEATURE_ROOM
static bool matches_room(const xiaotai_json_doc_t *doc, int object, const char *room)
{
    int index = xiaotai_json_get(doc, object, "room_id");
    char echo[128];
    size_t n;
    if (index < 0) return true;
    if (xiaotai_json_string(doc, index, echo, sizeof echo, &n) || !n || n != strlen(echo)) return false;
    const char *separator = strrchr(echo, ':');
    return !strcmp(echo, room) ||
           (separator && separator != echo && separator[1] != '\0' && !strcmp(separator + 1, room));
}

#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
#define ROOM_OUTPUT_CODEC "opus"
#define ROOM_OUTPUT_RATE 16000
#else
#define ROOM_OUTPUT_CODEC "g711a"
#define ROOM_OUTPUT_RATE 8000
#endif

static bool room_format(const xiaotai_json_doc_t *doc, int result, bool output)
{
    int audio = xiaotai_json_get(doc, result, output ? "output_audio" : "input_audio");
    int64_t n;
    return xiaotai_json_equals(doc, xiaotai_json_get(doc, audio, "codec"), output ? ROOM_OUTPUT_CODEC : "g711a") &&
           !xiaotai_json_int(doc, xiaotai_json_get(doc, audio, "channels"), &n) && n == 1 &&
           !xiaotai_json_int(doc, xiaotai_json_get(doc, audio, "sample_rate"), &n) &&
           n == (output ? ROOM_OUTPUT_RATE : 8000);
}

static bool valid_join(const xiaotai_json_doc_t *doc, int result)
{
    char session[65];
    size_t n;
    return !xiaotai_json_string(doc, xiaotai_json_get(doc, result, "session_id"), session, sizeof session, &n) &&
           n && n == strlen(session) && room_format(doc, result, false) && room_format(doc, result, true);
}

static Signal room_response(Requests *set, const xiaotai_json_doc_t *doc, const char *room)
{
    Signal signal = {.generation = 0};
    int64_t id;
    if (xiaotai_json_int(doc, xiaotai_json_get(doc, 0, "id"), &id) || id <= 0) return signal;
    for (size_t i = set->count; i; --i) {
        Correlation *entry = &set->items[i - 1];
        if (entry->wire != id) continue;
        entry->wire = 0;
        signal.request_id = entry->request;
        const bool join = set->joining == id;
        if (join) set->joining = 0;
        signal.kind = join ? XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT : XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT;
        int result = xiaotai_json_get(doc, 0, "result");
        if (result < 0 || doc->tokens[result].type != XIAOTAI_JSON_OBJECT ||
            xiaotai_json_get(doc, 0, "error") >= 0 || !matches_room(doc, result, room) ||
            (join && !valid_join(doc, result)))
            signal.result = XIAOTAI_ERR_INVALID_RESPONSE;
        break;
    }
    return signal;
}
#endif
