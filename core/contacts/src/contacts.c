// SPDX-License-Identifier: MIT
/* Contacts book: include/xiaotai/contacts.h. */
#include "xiaotai/contacts.h"

#include <string.h>

static const char *const k_sources[XIAOTAI_CONTACT_SOURCES] = {"device", "wechat"};
/* The service's type text of each source. */
static const char *const k_types[XIAOTAI_CONTACT_SOURCES] = {"device", "voip"};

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

/* Copies source into dest (capacity with the terminator), cut before the
 * first character that does not fit or is not well formed. */
static void copy_utf8(char *dest, size_t capacity, const char *source)
{
    size_t used = 0;
    while (*source) {
        const size_t width = utf8_width((unsigned char)*source);
        if (!width || used + width >= capacity) break;
        size_t present = 1;
        while (present < width && source[present]) ++present;
        if (present < width || !utf8_char((const unsigned char *)source, width)) break;
        memcpy(dest + used, source, width);
        used += width;
        source += width;
    }
    dest[used] = '\0';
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

/* A string member: 1 when present and a well-formed text that fits, 0 when
 * absent or null, -1 otherwise (out is "" then). */
static int member(const xiaotai_json_doc_t *doc, int object, const char *key, char *out, size_t capacity)
{
    out[0] = '\0';
    const int index = xiaotai_json_get(doc, object, key);
    if (index < 0 || doc->tokens[index].type == XIAOTAI_JSON_NULL) return 0;
    if (doc->tokens[index].type != XIAOTAI_JSON_STRING ||
        xiaotai_json_string(doc, index, out, capacity, NULL) != XIAOTAI_OK || !utf8(out)) {
        out[0] = '\0';
        return -1;
    }
    return 1;
}

/* One element of data.contacts into *c; false when it is to be skipped. */
static bool read_entry(const xiaotai_json_doc_t *doc, int item, xiaotai_contact_t *c)
{
    if (doc->tokens[item].type != XIAOTAI_JSON_OBJECT) return false;
    memset(c, 0, sizeof *c);
    const int type = xiaotai_json_get(doc, item, "type");
    if (type < 0) return false;
    unsigned source = 0;
    while (source < XIAOTAI_CONTACT_SOURCES && !xiaotai_json_equals(doc, type, k_types[source])) ++source;
    if (source == XIAOTAI_CONTACT_SOURCES) return false;
    c->source = (xiaotai_contact_source_t)source;
    if (member(doc, item, "device_id", c->id, sizeof c->id) != 1 || !c->id[0]) return false;
    /* The remark, else the service's name; a name that is not text or longer
     * than a remark may be counts as absent, as in 2.x. */
    static const char *const names[] = {"remark", "name", "device_name"};
    char name[256 + 1] = "";
    for (size_t i = 0; i < sizeof names / sizeof names[0] && !name[0]; ++i)
        if (member(doc, item, names[i], name, sizeof name) != 1) name[0] = '\0';
    copy_utf8(c->name, sizeof c->name, name);
    const int got = member(doc, item, "number", c->number, sizeof c->number);
    if (got < 0 || (got == 1 && !dial_number(c->number))) return false;
    if (c->source == XIAOTAI_CONTACT_DEVICE) {
        bool online;
        if (xiaotai_json_bool(doc, xiaotai_json_get(doc, item, "online"), &online) == XIAOTAI_OK) {
            c->online_known = true;
            c->online = online;
        }
    }
    return true;
}

xiaotai_err_t xiaotai_contacts_load(xiaotai_contacts_t *book, const char *text, size_t length,
                                    xiaotai_json_token_t *tokens, size_t token_capacity)
{
    if (book == NULL || book->entries == NULL || text == NULL || tokens == NULL || token_capacity == 0)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_json_doc_t doc;
    size_t count = 0;
    const xiaotai_err_t parsed = xiaotai_json_parse(text, length, tokens, token_capacity, &count, &doc);
    if (parsed != XIAOTAI_OK) return parsed == XIAOTAI_ERR_INVALID_SIZE ? parsed : XIAOTAI_ERR_INVALID_ARG;
    int64_t code = 0;
    const int list = xiaotai_json_find(&doc, 0, "data.contacts");
    if (doc.tokens[0].type != XIAOTAI_JSON_OBJECT ||
        xiaotai_json_int(&doc, xiaotai_json_get(&doc, 0, "code"), &code) != XIAOTAI_OK || code != 200 || list < 0 ||
        doc.tokens[list].type != XIAOTAI_JSON_ARRAY)
        return XIAOTAI_ERR_INVALID_ARG;
    book->count = 0;
    memset(book->totals, 0, sizeof book->totals);
    book->skipped = book->dropped = 0;
    for (size_t i = 0;; ++i) {
        const int item = xiaotai_json_at(&doc, list, i);
        if (item < 0) break;
        xiaotai_contact_t c;
        if (!read_entry(&doc, item, &c) || index_of(book, (int)c.source, c.id) >= 0) {
            if (book->skipped < UINT16_MAX) ++book->skipped;
            continue;
        }
        if (book->totals[c.source] < UINT16_MAX) ++book->totals[c.source];
        if (book->count < book->capacity) {
            book->entries[book->count++] = c;
        } else if (book->dropped < UINT16_MAX) {
            ++book->dropped;
        }
    }
    ++book->revision;
    return XIAOTAI_OK;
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
