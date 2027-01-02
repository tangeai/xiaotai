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
    bool request_pending;
} Roster;

/* Coalesce deltas from one poll. Never call back into the backend from
 * on_command: even a send can synchronously deliver another notification. */
static void request_snapshot(Run *r, xiaotai_rtc_backend_t b)
{
    static const uint8_t request[] = "{\"jsonrpc\":\"2.0\",\"method\":\"get_room_snapshot\"}";
    if (!b.ops || !b.ops->command || !r->roster || !r->roster->request_pending ||
        !r->joined || !current(r, r->conn)) return;
    r->roster->request_pending = false;
    int detail = 0;
    if (b.ops->command(b.self, r->conn, ROOM_WORD, request, sizeof request - 1, &detail))
        XIAOTAI_LOGW("rtc", "room snapshot request failed");
}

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

static bool member_text(const xiaotai_json_doc_t *doc, int key, char dst[65])
{
    size_t n;
    return key >= 0 && !xiaotai_json_string(doc, key, dst, 65, &n) && n == strlen(dst) &&
           strspn(dst, " \t\r\n\v\f") < n;
}

static bool participant(const xiaotai_json_doc_t *doc, int obj, Members *m, bool left, bool mic)
{
    char id[65] = {0}, name[65] = {0};
    int key = xiaotai_json_get(doc, obj, "participant_id");
    int device = xiaotai_json_get(doc, obj, "device_id");
    if (!member_text(doc, key, id) && !member_text(doc, device, id)) return false;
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
    if (mic && (state < 0 || doc->tokens[state].type != XIAOTAI_JSON_STRING ||
                doc->tokens[state].start == doc->tokens[state].end)) return false;
    Participant *p = &m->items[i];
    if (!mic) {
        if (!member_text(doc, xiaotai_json_get(doc, obj, "name"), name) &&
            !member_text(doc, xiaotai_json_get(doc, obj, "device_name"), name) &&
            !member_text(doc, device, name))
            strcpy(name, id);
        if (i == m->count) m->count++;
        *p = (Participant){.id = ""};
        strcpy(p->id, id);
        strcpy(p->name, name);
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
        bool left = xiaotai_json_equals(doc, method, "participant_left");
        bool mic = xiaotai_json_equals(doc, method, "participant_mic_state_changed") ||
                   xiaotai_json_equals(doc, method, "mic_state_changed");
        if (!left && !mic && !xiaotai_json_equals(doc, method, "participant_joined")) return false;
        book->request_pending = true;
        if (book->needs_snapshot) return false;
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

/* A roster refresh, a change of order or a listener joining must not
 * rearm the first packet. Only a new speaking edge does so. */
static bool new_speaker(const Members *before, const Members *next, const char *self)
{
    for (unsigned i = 0; i < next->count; ++i) {
        const Participant *p = &next->items[i];
        if (!p->speaking || !strcmp(p->id, self)) continue;
        unsigned j = 0;
        while (j < before->count && strcmp(p->id, before->items[j].id)) ++j;
        if (j == before->count || !before->items[j].speaking) return true;
    }
    return false;
}

static bool update_roster(Run *r, const xiaotai_json_doc_t *doc, int method, int params)
{
    Roster *book = r->roster;
    xiaotai_critical_enter(&r->lock);
    unsigned current = r->roster_published, pinned = r->roster_pinned;
    xiaotai_critical_exit(&r->lock);
    if (current >= 3U) return false;
    unsigned slot = 0;
    while (slot == current || slot == pinned)
        ++slot;
    const Members *before = &book->slots[current];
    Members *next = &book->slots[slot];
    if (!decode_members(book, doc, method, params, before, next)) return false;
    if (new_speaker(before, next, r->session->data->device)) r->nodes.rx_seen = false;
    xiaotai_critical_enter(&r->lock);
    r->roster_published = slot;
    pinned = r->roster_pinned;
    xiaotai_critical_exit(&r->lock);
    /* After a large drop, retire oversized spare buffers. New readers can
     * only pin slot; a pre-existing reader was sampled at publication. */
    for (unsigned i = 0; i < 3; ++i)
        if (i != slot && i != pinned && book->slots[i].capacity > 2 * next->count)
            release_members(&book->slots[i]);
    return true;
}
