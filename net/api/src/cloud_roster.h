// SPDX-License-Identifier: MIT
#pragma once
/* Room snapshots are decoded into an unpublished slot. Only the RTC
 * owner publishes revisions and retires unused storage. */
#include "cloud_signal.h"
#include "xiaotai/port/log.h"

typedef struct {
    char id[65], name[65];
    bool speaking;
} Participant;
enum { MEMBER_LIMIT = 100 };
typedef struct {
    Participant *items;
    unsigned count, capacity;
    uint64_t revision;
} Members;

/* Pure-data roster slots in XIAOTAI_MEM_BULK (no sync primitives or atomics).
 * One owner publishes, one serialized worker reads via roster_published/pinned
 * under Run.lock. */
typedef struct Roster {
    Requests requests;
    Members slots[3];
    bool needs_snapshot;
} Roster;

static void release_members(Members *m)
{
    if (m->items) {
        erase(m->items, m->capacity * sizeof *m->items);
        xiaotai_mem_free(m->items);
    }
    *m = (Members){.items = NULL};
}

/* Only resize an unpublished, unpinned slot. Reuse its storage for mic
 * changes and never keep both old and new allocations during growth. */
static bool prepare_members(Roster *book, Members *m, unsigned needed)
{
    if (needed > MEMBER_LIMIT) needed = MEMBER_LIMIT;
    if (m->capacity > 2 * needed)
        release_members(m);
    if (m->capacity < needed) {
        release_members(m);
        m->items = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, needed * sizeof *m->items);
        if (!m->items) {
            if (!book->needs_snapshot)
                XIAOTAI_LOGW("rtc", "room roster allocation failed; waiting for snapshot");
            book->needs_snapshot = true;
            return false;
        }
        m->capacity = needed;
    }
    m->count = 0;
    return true;
}

static bool participant(const xiaotai_json_doc_t *doc, int obj, Members *m, bool left, bool mic)
{
    char id[65] = {0}, name[65] = {0};
    int key = xiaotai_json_get(doc, obj, "participant_id");
    int device = xiaotai_json_get(doc, obj, "device_id");
    if (xiaotai_json_string(doc, key >= 0 ? key : device, id, sizeof id, NULL) || !*id) return false;
    unsigned i = 0;
    while (i < m->count && strcmp(id, m->items[i].id))
        i++;
    if (left) {
        if (i == m->count) return false;
        memmove(&m->items[i], &m->items[i + 1], (m->count - i - 1) * sizeof(Participant));
        m->items[--m->count] = (Participant){.id = ""};
        return true;
    }
    if (i == m->capacity || (mic && i == m->count)) return false;
    int state = xiaotai_json_get(doc, obj, "mic_state");
    bool speaking = xiaotai_json_equals(doc, state, "speaking");
    if ((state >= 0 || mic) && !speaking && !xiaotai_json_equals(doc, state, "off")) return false;
    Participant *p = &m->items[i];
    if (!mic) {
        int label = xiaotai_json_get(doc, obj, "name");
        if (label < 0) label = xiaotai_json_get(doc, obj, "device_name");
        if (label < 0) label = device;
        if (label >= 0 && xiaotai_json_string(doc, label, name, sizeof name, NULL)) return false;
        if (i == m->count) m->count++;
        *p = (Participant){.id = ""};
        strcpy(p->id, id);
        strcpy(p->name, *name ? name : id);
    }
    p->speaking = speaking;
    return true;
}

static bool decode_members(Roster *book, const xiaotai_json_doc_t *doc, int method, int params,
                           const Members *before, Members *next)
{
    if (xiaotai_json_equals(doc, method, "room_snapshot")) {
        int list = xiaotai_json_get(doc, params, "participants");
        if (list < 0 || doc->tokens[list].type != XIAOTAI_JSON_ARRAY) return false;
        if (!prepare_members(book, next, doc->tokens[list].children)) return false;
        for (unsigned i = 0; i < doc->tokens[list].children; i++)
            if (!participant(doc, xiaotai_json_at(doc, list, i), next, false, false)) return false;
        book->needs_snapshot = false;
    } else {
        if (book->needs_snapshot) return false;
        bool left = xiaotai_json_equals(doc, method, "participant_left");
        bool mic = xiaotai_json_equals(doc, method, "participant_mic_state_changed") ||
                   xiaotai_json_equals(doc, method, "mic_state_changed");
        if (!left && !mic && !xiaotai_json_equals(doc, method, "participant_joined")) return false;
        if (!prepare_members(book, next, before->count + (!left && !mic))) return false;
        next->count = before->count;
        if (before->count)
            memcpy(next->items, before->items, before->count * sizeof *next->items);
        int nested = xiaotai_json_get(doc, params, "participant");
        if (!participant(doc, nested >= 0 ? nested : params, next, left, mic)) return false;
    }
    if (before->count == next->count &&
        (!next->count || !memcmp(before->items, next->items, next->count * sizeof *next->items))) return false;
    next->revision = before->revision + 1;
    return true;
}
