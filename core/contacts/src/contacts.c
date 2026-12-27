// SPDX-License-Identifier: MIT
/* Contacts book: include/xiaotai/contacts.h. */
#include "xiaotai/contacts.h"
#include "xiaotai/cloud_contacts.h"
#include "xiaotai/port/mem.h"

#include <string.h>

static const char *const k_sources[XIAOTAI_CONTACT_SOURCES] = {"device", "wechat"};
/* ------------------------------------------------------------------ helpers */

static size_t utf8_width(unsigned char lead)
{
    if (lead < 0x80U) return 1;
    if (lead >= 0xC2U && lead <= 0xDFU) return 2;
    if (lead >= 0xE0U && lead <= 0xEFU) return 3;
    if (lead >= 0xF0U && lead <= 0xF4U) return 4;
    return 0;
}

/* One whole character of width bytes at text (no overlong forms, no
 * surrogates, nothing above U+10FFFF). */
static bool utf8_char(const unsigned char *text, size_t width)
{
    if (!width) return false;
    for (size_t i = 1; i < width; ++i)
        if ((text[i] & 0xC0U) != 0x80U) return false;
    return !(width >= 3U && ((text[0] == 0xE0U && text[1] < 0xA0U) || (text[0] == 0xEDU && text[1] >= 0xA0U) ||
                             (text[0] == 0xF0U && text[1] < 0x90U) || (text[0] == 0xF4U && text[1] >= 0x90U)));
}

static bool utf8(const char *text)
{
    for (size_t i = 0; text[i];) {
        const size_t width = utf8_width((unsigned char)text[i]);
        for (size_t j = 1; j < width; ++j)
            if (!text[i + j]) return false;
        if (!utf8_char((const unsigned char *)text + i, width)) return false;
        i += width;
    }
    return true;
}

/* A dial number: 1..XIAOTAI_CONTACT_NUMBER_MAX digits, an optional leading '+'. */
static bool dial_number(const char *number)
{
    size_t digits = 0;
    for (size_t i = number[0] == '+' ? 1U : 0U; number[i]; ++i) {
        if (number[i] < '0' || number[i] > '9') return false;
        ++digits;
    }
    return digits > 0 && strlen(number) <= XIAOTAI_CONTACT_NUMBER_MAX;
}

static bool terminated(const char *text, size_t capacity) { return memchr(text, '\0', capacity) != NULL; }

static bool source_valid(int source)
{
    return source == XIAOTAI_CONTACT_ANY || (source >= 0 && (unsigned)source < XIAOTAI_CONTACT_SOURCES);
}

static bool same_source(const xiaotai_contact_t *entry, int source)
{
    return source == XIAOTAI_CONTACT_ANY || (int)entry->source == source;
}

static int index_of(const xiaotai_contacts_t *book, int source, const char *id)
{
    for (uint16_t i = 0; i < book->count; ++i)
        if (same_source(&book->entries[i], source) && !strcmp(book->entries[i].id, id)) return (int)i;
    return -1;
}

static bool valid_contact(const xiaotai_contact_t *c)
{
    return (unsigned)c->source < XIAOTAI_CONTACT_SOURCES && terminated(c->id, sizeof c->id) && c->id[0] &&
           terminated(c->name, sizeof c->name) && terminated(c->number, sizeof c->number) && utf8(c->id) &&
           utf8(c->name) && (!c->number[0] || dial_number(c->number)) && (!c->online || c->online_known);
}

/* --------------------------------------------------------------------- book */

xiaotai_err_t xiaotai_contacts_init(xiaotai_contacts_t *book, xiaotai_contact_t *storage, size_t capacity)
{
    if (book == NULL) return XIAOTAI_ERR_INVALID_ARG;
    memset(book, 0, sizeof *book);
    if (storage == NULL || capacity == 0 || capacity > XIAOTAI_CONTACTS_CAPACITY_MAX) return XIAOTAI_ERR_INVALID_ARG;
    book->entries = storage;
    book->capacity = (uint16_t)capacity;
    return XIAOTAI_OK;
}

void xiaotai_contacts_clear(xiaotai_contacts_t *book)
{
    if (book == NULL) return;
    book->count = 0;
    memset(book->totals, 0, sizeof book->totals);
    book->skipped = book->dropped = 0;
    ++book->revision;
}

xiaotai_err_t xiaotai_contacts_add(xiaotai_contacts_t *book, const xiaotai_contact_t *contact)
{
    if (book == NULL || book->entries == NULL || contact == NULL || !valid_contact(contact))
        return XIAOTAI_ERR_INVALID_ARG;
    const int at = index_of(book, (int)contact->source, contact->id);
    if (at < 0 && book->count >= book->capacity) return XIAOTAI_ERR_NO_MEM;
    xiaotai_contact_t *slot = &book->entries[at < 0 ? book->count++ : (uint16_t)at];
    *slot = *contact;
    if (!slot->online_known) slot->online = false;
    ++book->revision;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_contacts_remove(xiaotai_contacts_t *book, xiaotai_contact_source_t source, const char *id)
{
    if (book == NULL || id == NULL || (unsigned)source >= XIAOTAI_CONTACT_SOURCES) return XIAOTAI_ERR_INVALID_ARG;
    const int at = index_of(book, (int)source, id);
    if (at < 0) return XIAOTAI_ERR_NOT_FOUND;
    memmove(&book->entries[at], &book->entries[at + 1],
            (size_t)(book->count - (uint16_t)at - 1U) * sizeof *book->entries);
    --book->count;
    ++book->revision;
    return XIAOTAI_OK;
}

/* --------------------------------------------------------------- the list */

static xiaotai_contact_t from_service(const xiaotai_cloud_service_contact *item)
{
    xiaotai_contact_t entry = {
        .source = item->source == XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE ? XIAOTAI_CONTACT_DEVICE : XIAOTAI_CONTACT_WECHAT,
        .online_known = item->online_known,
        .online = item->online,
    };
    _Static_assert(sizeof entry.id == sizeof item->id && sizeof entry.name == sizeof item->name &&
                   sizeof entry.number == sizeof item->number, "contact field capacities");
    memcpy(entry.id, item->id, sizeof entry.id);
    memcpy(entry.name, item->name, sizeof entry.name);
    memcpy(entry.number, item->number, sizeof entry.number);
    return entry;
}

xiaotai_err_t xiaotai_contacts_import(xiaotai_contacts_t *book, const xiaotai_cloud_contacts *list)
{
    if (!book || !book->entries || !book->capacity || book->capacity > XIAOTAI_CONTACTS_CAPACITY_MAX || !list)
        return XIAOTAI_ERR_INVALID_ARG;
    if (list->count > book->capacity) return XIAOTAI_ERR_INVALID_SIZE;
    if (list->count && !list->items) return XIAOTAI_ERR_INVALID_ARG;
    const uintptr_t src = (uintptr_t)list->items, dst = (uintptr_t)book->entries;
    if (list->count && (src >= dst ? src - dst < book->capacity * sizeof *book->entries
                                   : dst - src < list->count * sizeof *list->items))
        return XIAOTAI_ERR_INVALID_ARG;

    /* Validate the entire borrowed list before touching the owner's storage. */
    unsigned devices = 0;
    for (size_t i = 0; i < list->count; ++i) {
        const xiaotai_cloud_service_contact *item = &list->items[i];
        if (item->source == XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE) ++devices;
        else if (item->source != XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT || item->online_known)
            return XIAOTAI_ERR_INVALID_ARG;
        const xiaotai_contact_t entry = from_service(item);
        if (!valid_contact(&entry)) return XIAOTAI_ERR_INVALID_ARG;
        for (size_t j = 0; j < i; ++j)
            if (list->items[j].source == item->source && !strcmp(list->items[j].id, item->id))
                return XIAOTAI_ERR_INVALID_ARG;
    }
    /* A saturated counter is a lower bound. */
    unsigned totals = (unsigned)list->devices + list->wechat;
    unsigned accepted = (unsigned)list->count + list->dropped;
    if (devices > list->devices || list->count - devices > list->wechat ||
        (totals > accepted && list->dropped != UINT16_MAX) ||
        (totals < accepted && list->devices != UINT16_MAX && list->wechat != UINT16_MAX))
        return XIAOTAI_ERR_INVALID_ARG;
    for (size_t i = 0; i < list->count; ++i) book->entries[i] = from_service(&list->items[i]);
    book->count = list->count;
    book->totals[XIAOTAI_CONTACT_DEVICE] = list->devices;
    book->totals[XIAOTAI_CONTACT_WECHAT] = list->wechat;
    book->skipped = list->skipped;
    book->dropped = list->dropped;
    ++book->revision;
    return XIAOTAI_OK;
}

/* Temporary compatibility for the caller-supplied token budget in contacts.h.
 * New callers decode into their own storage and import directly. */
xiaotai_err_t xiaotai_contacts_load(xiaotai_contacts_t *book, const char *text, size_t length,
                                    xiaotai_json_token_t *tokens, size_t token_capacity)
{
    if (!book || !book->entries || !book->capacity || book->capacity > XIAOTAI_CONTACTS_CAPACITY_MAX ||
        !text || !tokens || !token_capacity)
        return XIAOTAI_ERR_INVALID_ARG;
    size_t count;
    xiaotai_err_t err = xiaotai_json_parse(text, length, tokens, token_capacity, &count, NULL);
    if (err) return err;
    xiaotai_cloud_service_contact *items = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, book->capacity * sizeof *items);
    if (!items) return XIAOTAI_ERR_NO_MEM;
    xiaotai_cloud_contacts list;
    err = xiaotai_cloud_contacts_decode(text, length, items, book->capacity, &list);
    if (!err) err = xiaotai_contacts_import(book, &list);
    xiaotai_mem_free(items);
    return err == XIAOTAI_ERR_INVALID_RESPONSE ? XIAOTAI_ERR_INVALID_ARG : err;
}

/* ------------------------------------------------------------------ lookups */

size_t xiaotai_contacts_count(const xiaotai_contacts_t *book, int source)
{
    if (book == NULL || !source_valid(source)) return 0;
    size_t n = 0;
    for (uint16_t i = 0; i < book->count; ++i) n += same_source(&book->entries[i], source);
    return n;
}

xiaotai_err_t xiaotai_contacts_at(const xiaotai_contacts_t *book, int source, size_t index,
                                  xiaotai_contact_t *contact)
{
    if (book == NULL || contact == NULL || !source_valid(source)) return XIAOTAI_ERR_INVALID_ARG;
    for (uint16_t i = 0; i < book->count; ++i) {
        if (!same_source(&book->entries[i], source) || index--) continue;
        *contact = book->entries[i];
        return XIAOTAI_OK;
    }
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_contacts_find(const xiaotai_contacts_t *book, const char *id, int source,
                                    xiaotai_contact_t *contact)
{
    if (book == NULL || id == NULL || contact == NULL || !source_valid(source)) return XIAOTAI_ERR_INVALID_ARG;
    const int at = id[0] ? index_of(book, source, id) : -1;
    if (at < 0) return XIAOTAI_ERR_NOT_FOUND;
    *contact = book->entries[at];
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_contacts_by_number(const xiaotai_contacts_t *book, const char *number,
                                         xiaotai_contact_t *contact)
{
    if (book == NULL || number == NULL || contact == NULL) return XIAOTAI_ERR_INVALID_ARG;
    char wanted[XIAOTAI_CONTACT_NUMBER_MAX + 1U];
    size_t used = 0;
    for (const char *p = number; *p; ++p) {
        if (*p == ' ' || *p == '-') continue;
        if (used + 1U >= sizeof wanted) return XIAOTAI_ERR_NOT_FOUND;
        wanted[used++] = *p;
    }
    wanted[used] = '\0';
    if (!used || !dial_number(wanted)) return XIAOTAI_ERR_NOT_FOUND;
    int found = -1;
    for (uint16_t i = 0; i < book->count; ++i) {
        if (strcmp(book->entries[i].number, wanted)) continue;
        if (found >= 0) return XIAOTAI_ERR_INVALID_STATE;
        found = (int)i;
    }
    if (found < 0) return XIAOTAI_ERR_NOT_FOUND;
    *contact = book->entries[found];
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_contacts_caller(const xiaotai_contacts_t *book, const char *peer, xiaotai_contact_t *contact)
{
    const xiaotai_err_t err = xiaotai_contacts_find(book, peer, XIAOTAI_CONTACT_ANY, contact);
    if (err != XIAOTAI_ERR_NOT_FOUND) return err;
    return xiaotai_contacts_by_number(book, peer, contact) == XIAOTAI_OK ? XIAOTAI_OK : XIAOTAI_ERR_NOT_FOUND;
}

static bool ascii_space(unsigned char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

/* The name without ASCII white space, ASCII letters lower-cased; false when
 * nothing is left or it does not fit. */
static bool normalize(const char *input, char *output, size_t capacity)
{
    size_t used = 0;
    for (const unsigned char *p = (const unsigned char *)input; *p; ++p) {
        if (ascii_space(*p)) continue;
        if (used + 1U >= capacity) return false;
        output[used++] = (char)(*p >= 'A' && *p <= 'Z' ? *p + ('a' - 'A') : *p);
    }
    output[used] = '\0';
    return used > 0;
}

xiaotai_err_t xiaotai_contacts_match(const xiaotai_contacts_t *book, const char *name, int source, const char *id,
                                     xiaotai_contact_t *contact, size_t *matches)
{
    if (matches) *matches = 0;
    if (book == NULL || contact == NULL || !source_valid(source)) return XIAOTAI_ERR_INVALID_ARG;
    char target[XIAOTAI_CONTACT_ID_MAX + 1U];
    if (name == NULL || !normalize(name, target, sizeof target)) return XIAOTAI_ERR_NOT_FOUND;
    size_t found = 0;
    const xiaotai_contact_t *match = NULL;
    for (uint16_t i = 0; i < book->count; ++i) {
        const xiaotai_contact_t *entry = &book->entries[i];
        char candidate[XIAOTAI_CONTACT_ID_MAX + 1U];
        const char *shown = entry->name[0] ? entry->name : entry->id;
        if (!same_source(entry, source) || !normalize(shown, candidate, sizeof candidate) || strcmp(candidate, target))
            continue;
        ++found;
        match = entry;
    }
    if (found > 1) {
        if (matches) *matches = found;
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (found == 0 || (id && id[0] && strcmp(match->id, id))) return XIAOTAI_ERR_NOT_FOUND;
    *contact = *match;
    if (matches) *matches = 1;
    return XIAOTAI_OK;
}

const char *xiaotai_contacts_source_name(int source)
{
    return source >= 0 && (unsigned)source < XIAOTAI_CONTACT_SOURCES ? k_sources[source] : NULL;
}
