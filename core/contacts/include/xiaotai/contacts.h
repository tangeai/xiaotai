// SPDX-License-Identifier: MIT
#pragma once
/* Contacts (L2): the people and devices this device may call, as a book the
 * caller owns. Two sources: other devices ("device" in the service's list)
 * and WeChat users reached through the WeChat call service ("voip"). The book
 * stores and answers; it fetches, dials and shows nothing.
 *
 * Migrated from the cache, list reading and name matching of the 2.x
 * contacts module (sdk/modules/xiaotai_mod_contacts): the same list format
 *   {"code":200,"data":{"contacts":[
 *     {"type":"device","device_id":"...","remark":"...","name":"...","online":true,"number":"8001"},
 *     {"type":"voip","device_id":"...","name":"..."}]}}
 * the same name rule (the remark, else "name", else "device_name", cut at a
 * character boundary) and the same matching of a spoken or typed name (ASCII
 * white space removed, ASCII letters lower-cased, exactly one match). New in
 * 3.0: a dial number per contact ("number": up to 20 digits, a leading '+'
 * allowed) and the lookup of a caller by id or number.
 *
 * Storage: an array of capacity entries the caller gives to
 * xiaotai_contacts_init(); nothing is allocated, nothing is locked. One task
 * owns a book (for the desk, the framework's business task); readers on other
 * tasks need the owner's lock. Plain C11 over common/json; no vendor or RTOS
 * types. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/json.h"
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Text lengths without the terminator. */
#define XIAOTAI_CONTACT_ID_MAX 64U
#define XIAOTAI_CONTACT_NAME_MAX 64U
#define XIAOTAI_CONTACT_NUMBER_MAX 20U
/* The book's largest capacity. */
#define XIAOTAI_CONTACTS_CAPACITY_MAX 256U

/* Where a contact comes from. */
typedef enum {
    XIAOTAI_CONTACT_DEVICE = 0, /* another device: "type":"device" */
    XIAOTAI_CONTACT_WECHAT,     /* a WeChat user: "type":"voip" */
} xiaotai_contact_source_t;
#define XIAOTAI_CONTACT_SOURCES 2U
/* Source argument meaning "every source". */
#define XIAOTAI_CONTACT_ANY (-1)

typedef struct {
    xiaotai_contact_source_t source;
    /* The contact's id ("device_id" in the list). Never empty; unique within
     * its source. */
    char id[XIAOTAI_CONTACT_ID_MAX + 1U];
    /* The remark, else the service's name, else "" (the application then
     * shows the id). UTF-8, cut at a character boundary. */
    char name[XIAOTAI_CONTACT_NAME_MAX + 1U];
    /* Dial number: digits with an optional leading '+', or "" for none. */
    char number[XIAOTAI_CONTACT_NUMBER_MAX + 1U];
    /* Devices only, and only when the list said ("online"). */
    bool online_known;
    bool online;
} xiaotai_contact_t;

typedef struct {
    xiaotai_contact_t *entries; /* the caller's storage */
    uint16_t capacity;
    uint16_t count;             /* entries in the book */
    /* Of the last list: entries accepted per source (also those beyond the
     * capacity), entries skipped (malformed, a duplicate id or an unknown
     * type) and entries dropped (accepted but beyond the capacity). */
    uint16_t totals[XIAOTAI_CONTACT_SOURCES];
    uint16_t skipped;
    uint16_t dropped;
    /* Increases with every change of the book. */
    uint32_t revision;
} xiaotai_contacts_t;

/* [owner] An empty book over storage (capacity entries, 1 ..
 * XIAOTAI_CONTACTS_CAPACITY_MAX). XIAOTAI_ERR_INVALID_ARG otherwise. */
xiaotai_err_t xiaotai_contacts_init(xiaotai_contacts_t *book, xiaotai_contact_t *storage, size_t capacity);

/* [owner] Empties the book. */
void xiaotai_contacts_clear(xiaotai_contacts_t *book);

/* [owner] Synchronously replace the book from a decoded list (cloud_contacts.h).
 * Copy entries in order, including source totals and skip/drop accounting.
 * A zero list empties the book. On OK advance revision once. INVALID_ARG for
 * an uninitialized book, NULL list, inconsistent counts or invalid entries,
 * INVALID_SIZE if count exceeds book capacity. Errors leave the book intact.
 * The borrowed list must not overlap book storage. */
struct xiaotai_cloud_contacts;
xiaotai_err_t xiaotai_contacts_import(xiaotai_contacts_t *book, const struct xiaotai_cloud_contacts *list);

/* [owner] Replaces the whole book with the service's list (length bytes of
 * text, not necessarily terminated), read with the caller's token table.
 * Entries are kept in the list's order; a malformed entry (no or an empty or
 * too long id, a name or number that is not text, a number that is not a dial
 * number), a second entry with the same source and id, and an entry of
 * another type are skipped and counted. On any error the book is left as it
 * was:
 * XIAOTAI_ERR_INVALID_SIZE  more values than token_capacity (or the JSON
 *                           library's limits)
 * XIAOTAI_ERR_INVALID_ARG   not JSON, no "code" 200, or no data.contacts array */
xiaotai_err_t xiaotai_contacts_load(xiaotai_contacts_t *book, const char *text, size_t length,
                                    xiaotai_json_token_t *tokens, size_t token_capacity);

/* [owner] Adds one contact, or replaces the one with the same source and id
 * (its place kept). XIAOTAI_ERR_INVALID_ARG for a bad source, an empty or
 * unterminated id, name or number, malformed UTF-8 or a number that is not a
 * dial number; XIAOTAI_ERR_NO_MEM when the book is full. */
xiaotai_err_t xiaotai_contacts_add(xiaotai_contacts_t *book, const xiaotai_contact_t *contact);

/* [owner] Removes the contact with this source and id. XIAOTAI_ERR_NOT_FOUND
 * when there is none. */
xiaotai_err_t xiaotai_contacts_remove(xiaotai_contacts_t *book, xiaotai_contact_source_t source, const char *id);

/* [owner] Contacts of a source (or XIAOTAI_CONTACT_ANY) in the book. */
size_t xiaotai_contacts_count(const xiaotai_contacts_t *book, int source);

/* [owner] The index-th contact of a source (or XIAOTAI_CONTACT_ANY), in the
 * book's order. XIAOTAI_ERR_NOT_FOUND beyond the end; XIAOTAI_ERR_INVALID_ARG
 * for an unknown source. Every lookup copies into *contact only on
 * XIAOTAI_OK. */
xiaotai_err_t xiaotai_contacts_at(const xiaotai_contacts_t *book, int source, size_t index,
                                  xiaotai_contact_t *contact);

/* [owner] The contact with this id in a source (or XIAOTAI_CONTACT_ANY: the
 * first in the book's order). */
xiaotai_err_t xiaotai_contacts_find(const xiaotai_contacts_t *book, const char *id, int source,
                                    xiaotai_contact_t *contact);

/* [owner] The contact whose dial number is number, after removing spaces and
 * '-' from it. XIAOTAI_ERR_NOT_FOUND for none or "", XIAOTAI_ERR_INVALID_STATE
 * when several contacts share it (nothing copied). */
xiaotai_err_t xiaotai_contacts_by_number(const xiaotai_contacts_t *book, const char *number,
                                         xiaotai_contact_t *contact);

/* [owner] Who calls: the contact whose id is peer (any source), else whose
 * dial number is peer. XIAOTAI_ERR_NOT_FOUND when neither. */
xiaotai_err_t xiaotai_contacts_caller(const xiaotai_contacts_t *book, const char *peer, xiaotai_contact_t *contact);

/* [owner] A contact by a spoken or typed name (a contact without a name by
 * its id), compared after removing ASCII white space and lower-casing ASCII
 * letters. source: one source or XIAOTAI_CONTACT_ANY. id: when not NULL and
 * not "", the match must also have this id. XIAOTAI_OK: exactly one, copied;
 * XIAOTAI_ERR_NOT_FOUND: none; XIAOTAI_ERR_INVALID_STATE: several (*matches,
 * when not NULL, says how many). */
xiaotai_err_t xiaotai_contacts_match(const xiaotai_contacts_t *book, const char *name, int source, const char *id,
                                     xiaotai_contact_t *contact, size_t *matches);

/* [any] "device", "wechat"; NULL for anything else. */
const char *xiaotai_contacts_source_name(int source);

#ifdef __cplusplus
}
#endif
