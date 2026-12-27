// SPDX-License-Identifier: MIT
/* Contacts book: the service's list read into a book of device and WeChat
 * contacts (names by remark, name or device_name; dial numbers; online state
 * of devices); filtering by source; lookups by id, dial number, caller and
 * name; adding, replacing and removing. Refused or skipped: lists that are
 * not JSON, without code 200 or data.contacts, with more values than the
 * token table; entries of an unknown type, without an id, with a duplicate
 * id or a number that is not a dial number; a full book. All ids and names
 * are made up. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/contacts.h"
#include "xiaotai/cloud_contacts.h"

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

static xiaotai_json_token_t s_tokens[160];

/* Loads text from an exact-size heap copy, so a read past its end is caught. */
static xiaotai_err_t load(xiaotai_contacts_t *book, const char *text)
{
    const size_t length = strlen(text);
    char *copy = malloc(length ? length : 1U);
    CHECK(copy != NULL);
    memcpy(copy, text, length);
    xiaotai_cloud_service_contact items[8];
    xiaotai_cloud_contacts list;
    CHECK(book->capacity <= sizeof items / sizeof items[0]);
    xiaotai_err_t err = xiaotai_cloud_contacts_decode(copy, length, items, book->capacity, &list);
    if (!err) err = xiaotai_contacts_import(book, &list);
    free(copy);
    return err;
}

static const char LIST[] =
    "{\"code\":200,\"msg\":\"ok\",\"data\":{\"contacts\":["
    "{\"type\":\"device\",\"device_id\":\"dev-kitchen\",\"remark\":\"Kitchen\",\"name\":\"K-1\",\"online\":true,"
    "\"number\":\"8001\"},"
    "{\"type\":\"voip\",\"device_id\":\"wx-alice\",\"name\":\"\\u5c0f\\u738b\",\"wx_app_id\":\"app\","
    "\"number\":\"+8613800000000\"},"
    "{\"type\":\"device\",\"device_id\":\"dev-study\",\"device_name\":\"Study Room\",\"online\":false},"
    "{\"type\":\"voip\",\"device_id\":\"wx-bob\",\"remark\":null,\"name\":\"Bob\"},"
    "{\"type\":\"device\",\"device_id\":\"dev-garage\"},"
    "{\"type\":\"phone\",\"device_id\":\"p-1\"},"            /* unknown type */
    "{\"type\":\"device\",\"name\":\"no id\"},"              /* no id */
    "{\"type\":\"device\",\"device_id\":\"\"},"              /* empty id */
    "{\"type\":\"device\",\"device_id\":\"dev-kitchen\"},"   /* duplicate */
    "{\"type\":\"device\",\"device_id\":\"dev-x\",\"number\":\"80-01\"}," /* not a dial number */
    "{\"type\":\"device\",\"device_id\":7},"                 /* id not a string */
    "\"text\","
    "{\"device_id\":\"untyped\"}"
    "]}}";

static void reads_the_list(void)
{
    xiaotai_contact_t storage[8];
    xiaotai_contacts_t book;
    CHECK(xiaotai_contacts_init(&book, storage, 8) == XIAOTAI_OK);
    CHECK(load(&book, LIST) == XIAOTAI_OK);
    CHECK(book.count == 5 && book.skipped == 8 && book.dropped == 0);
    CHECK(book.totals[XIAOTAI_CONTACT_DEVICE] == 3 && book.totals[XIAOTAI_CONTACT_WECHAT] == 2);
    CHECK(xiaotai_contacts_count(&book, XIAOTAI_CONTACT_ANY) == 5);
    CHECK(xiaotai_contacts_count(&book, XIAOTAI_CONTACT_DEVICE) == 3);
    CHECK(xiaotai_contacts_count(&book, XIAOTAI_CONTACT_WECHAT) == 2);
    CHECK(xiaotai_contacts_count(&book, 5) == 0);

    xiaotai_contact_t c;
    /* Filtering by source keeps the list's order. */
    CHECK(xiaotai_contacts_at(&book, XIAOTAI_CONTACT_WECHAT, 0, &c) == XIAOTAI_OK);
    CHECK(!strcmp(c.id, "wx-alice") && !strcmp(c.name, "\xe5\xb0\x8f\xe7\x8e\x8b") &&
          !strcmp(c.number, "+8613800000000") && !c.online_known);
    CHECK(xiaotai_contacts_at(&book, XIAOTAI_CONTACT_WECHAT, 1, &c) == XIAOTAI_OK && !strcmp(c.name, "Bob"));
    CHECK(xiaotai_contacts_at(&book, XIAOTAI_CONTACT_WECHAT, 2, &c) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(xiaotai_contacts_at(&book, XIAOTAI_CONTACT_DEVICE, 0, &c) == XIAOTAI_OK);
    CHECK(!strcmp(c.id, "dev-kitchen") && !strcmp(c.name, "Kitchen") && c.online_known && c.online);
    CHECK(xiaotai_contacts_at(&book, XIAOTAI_CONTACT_DEVICE, 1, &c) == XIAOTAI_OK);
    CHECK(!strcmp(c.name, "Study Room") && c.online_known && !c.online && !c.number[0]);
    CHECK(xiaotai_contacts_at(&book, XIAOTAI_CONTACT_ANY, 4, &c) == XIAOTAI_OK && !strcmp(c.id, "dev-garage"));
    CHECK(!c.name[0] && !c.online_known);
    CHECK(xiaotai_contacts_at(&book, 9, 0, &c) == XIAOTAI_ERR_INVALID_ARG);

    /* By id, by number (spaces and '-' ignored), the caller of a call. */
    CHECK(xiaotai_contacts_find(&book, "wx-bob", XIAOTAI_CONTACT_WECHAT, &c) == XIAOTAI_OK);
    CHECK(xiaotai_contacts_find(&book, "wx-bob", XIAOTAI_CONTACT_DEVICE, &c) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(xiaotai_contacts_find(&book, "", XIAOTAI_CONTACT_ANY, &c) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(xiaotai_contacts_by_number(&book, "80 01", &c) == XIAOTAI_OK && !strcmp(c.id, "dev-kitchen"));
    CHECK(xiaotai_contacts_by_number(&book, "+86-138-0000-0000", &c) == XIAOTAI_OK && !strcmp(c.id, "wx-alice"));
    CHECK(xiaotai_contacts_by_number(&book, "8002", &c) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(xiaotai_contacts_by_number(&book, "", &c) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(xiaotai_contacts_by_number(&book, "abc", &c) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(xiaotai_contacts_by_number(&book, "123456789012345678901234567890", &c) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(xiaotai_contacts_caller(&book, "dev-study", &c) == XIAOTAI_OK && c.source == XIAOTAI_CONTACT_DEVICE);
    CHECK(xiaotai_contacts_caller(&book, "8001", &c) == XIAOTAI_OK && !strcmp(c.id, "dev-kitchen"));
    CHECK(xiaotai_contacts_caller(&book, "stranger", &c) == XIAOTAI_ERR_NOT_FOUND);

    /* By name: white space and ASCII case do not matter; a nameless contact
     * goes by its id; an id given along must agree. */
    size_t matches = 9;
    CHECK(xiaotai_contacts_match(&book, " study room ", XIAOTAI_CONTACT_ANY, NULL, &c, &matches) == XIAOTAI_OK);
    CHECK(matches == 1 && !strcmp(c.id, "dev-study"));
    CHECK(xiaotai_contacts_match(&book, "DEV-GARAGE", XIAOTAI_CONTACT_DEVICE, "", &c, NULL) == XIAOTAI_OK);
    CHECK(xiaotai_contacts_match(&book, "bob", XIAOTAI_CONTACT_DEVICE, NULL, &c, &matches) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(xiaotai_contacts_match(&book, "bob", XIAOTAI_CONTACT_WECHAT, "wx-other", &c, NULL) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(xiaotai_contacts_match(&book, "   ", XIAOTAI_CONTACT_ANY, NULL, &c, NULL) == XIAOTAI_ERR_NOT_FOUND);

    /* Two contacts of the same name: ambiguous, nothing copied. */
    xiaotai_contact_t twin = {.source = XIAOTAI_CONTACT_WECHAT, .id = "wx-bob-2", .name = "BOB"};
    CHECK(xiaotai_contacts_add(&book, &twin) == XIAOTAI_OK);
    memset(&c, 0, sizeof c);
    CHECK(xiaotai_contacts_match(&book, "Bob", XIAOTAI_CONTACT_ANY, NULL, &c, &matches) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(matches == 2 && !c.id[0]);
    /* Two contacts of the same number: ambiguous. */
    xiaotai_contact_t same = {.source = XIAOTAI_CONTACT_DEVICE, .id = "dev-hall", .number = "8001"};
    CHECK(xiaotai_contacts_add(&book, &same) == XIAOTAI_OK);
    CHECK(xiaotai_contacts_by_number(&book, "8001", &c) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_contacts_caller(&book, "8001", &c) == XIAOTAI_ERR_NOT_FOUND);

    /* A list that does not fit: the first eight are kept, the rest counted. */
    CHECK(xiaotai_contacts_init(&book, storage, 3) == XIAOTAI_OK);
    CHECK(load(&book, LIST) == XIAOTAI_OK);
    CHECK(book.count == 3 && book.dropped == 2 && book.totals[XIAOTAI_CONTACT_DEVICE] == 3);
}

static void refused_lists(void)
{
    xiaotai_contact_t storage[4];
    xiaotai_contacts_t book;
    CHECK(xiaotai_contacts_init(&book, storage, 4) == XIAOTAI_OK);
    CHECK(load(&book, LIST) == XIAOTAI_OK && book.count == 4);
    const uint32_t revision = book.revision;
    static const char *const bad[] = {
        "",
        "not json",
        "[]",
        "{\"code\":200}",
        "{\"code\":500,\"data\":{\"contacts\":[]}}",
        "{\"code\":\"200\",\"data\":{\"contacts\":[]}}",
        "{\"code\":200,\"data\":{\"contacts\":{}}}",
        "{\"code\":200,\"data\":[]}",
        "{\"code\":200,\"data\":{\"contacts\":[}",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        if (load(&book, bad[i]) != XIAOTAI_ERR_INVALID_RESPONSE) {
            fprintf(stderr, "list %s was taken\n", bad[i]);
            exit(1);
        }
    }
    /* More values than the token table: the book is left as it was. */
    CHECK(xiaotai_contacts_load(&book, LIST, sizeof LIST - 1, s_tokens, 20) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(book.count == 4 && book.revision == revision);
    CHECK(xiaotai_contacts_load(&book, NULL, 0, s_tokens, 160) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_contacts_load(&book, "{}", 2, NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_contacts_t oversized = book;
    oversized.capacity = XIAOTAI_CONTACTS_CAPACITY_MAX + 1;
    CHECK(xiaotai_contacts_load(&oversized, LIST, sizeof LIST - 1, s_tokens, 1) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(!xiaotai_contacts_load(&book, LIST, sizeof LIST - 1, s_tokens, 160) && book.count == 4);
    /* An empty list empties the book. */
    CHECK(load(&book, "{\"code\":200,\"data\":{\"contacts\":[]}}") == XIAOTAI_OK && book.count == 0);
}

static void edits(void)
{
    xiaotai_contact_t storage[2];
    xiaotai_contacts_t book;
    CHECK(xiaotai_contacts_init(NULL, storage, 2) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_contacts_init(&book, NULL, 2) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_contacts_init(&book, storage, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_contacts_init(&book, storage, XIAOTAI_CONTACTS_CAPACITY_MAX + 1U) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_contacts_add(&book, &(xiaotai_contact_t){.id = "x"}) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_contacts_init(&book, storage, 2) == XIAOTAI_OK);

    xiaotai_contact_t a = {.source = XIAOTAI_CONTACT_DEVICE, .id = "dev-a", .name = "A", .number = "1"};
    xiaotai_contact_t b = {.source = XIAOTAI_CONTACT_WECHAT, .id = "dev-a", .name = "B"};
    CHECK(xiaotai_contacts_add(&book, &a) == XIAOTAI_OK);
    CHECK(xiaotai_contacts_add(&book, &b) == XIAOTAI_OK); /* same id, other source */
    xiaotai_contact_t c3 = {.source = XIAOTAI_CONTACT_DEVICE, .id = "dev-c"};
    CHECK(xiaotai_contacts_add(&book, &c3) == XIAOTAI_ERR_NO_MEM);
    /* Replacing keeps the place. */
    a.number[0] = '\0';
    strcpy(a.name, "A2");
    CHECK(xiaotai_contacts_add(&book, &a) == XIAOTAI_OK && book.count == 2);
    xiaotai_contact_t c;
    CHECK(xiaotai_contacts_at(&book, XIAOTAI_CONTACT_ANY, 0, &c) == XIAOTAI_OK && !strcmp(c.name, "A2"));

    /* Refused: empty id, bad source, bad UTF-8, bad number, unterminated text. */
    xiaotai_contact_t bad = {.source = XIAOTAI_CONTACT_DEVICE, .id = ""};
    CHECK(xiaotai_contacts_add(&book, &bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_contact_t){.source = (xiaotai_contact_source_t)2, .id = "x"};
    CHECK(xiaotai_contacts_add(&book, &bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_contact_t){.source = XIAOTAI_CONTACT_DEVICE, .id = "dev-a", .name = "\xc3"};
    CHECK(xiaotai_contacts_add(&book, &bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_contact_t){.source = XIAOTAI_CONTACT_DEVICE, .id = "dev-a", .number = "+"};
    CHECK(xiaotai_contacts_add(&book, &bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_contact_t){.source = XIAOTAI_CONTACT_DEVICE, .id = "dev-a", .number = "12#"};
    CHECK(xiaotai_contacts_add(&book, &bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_contact_t){.source = XIAOTAI_CONTACT_DEVICE};
    memset(bad.id, 'i', sizeof bad.id);
    CHECK(xiaotai_contacts_add(&book, &bad) == XIAOTAI_ERR_INVALID_ARG);

    CHECK(xiaotai_contacts_remove(&book, XIAOTAI_CONTACT_DEVICE, "dev-a") == XIAOTAI_OK);
    CHECK(xiaotai_contacts_remove(&book, XIAOTAI_CONTACT_DEVICE, "dev-a") == XIAOTAI_ERR_NOT_FOUND);
    CHECK(xiaotai_contacts_remove(&book, (xiaotai_contact_source_t)7, "dev-a") == XIAOTAI_ERR_INVALID_ARG);
    CHECK(book.count == 1 && xiaotai_contacts_count(&book, XIAOTAI_CONTACT_WECHAT) == 1);
    const uint32_t revision = book.revision;
    xiaotai_contacts_clear(&book);
    CHECK(book.count == 0 && book.revision == revision + 1U);

    CHECK(!strcmp(xiaotai_contacts_source_name(XIAOTAI_CONTACT_DEVICE), "device"));
    CHECK(!strcmp(xiaotai_contacts_source_name(XIAOTAI_CONTACT_WECHAT), "wechat"));
    CHECK(xiaotai_contacts_source_name(XIAOTAI_CONTACT_ANY) == NULL);
    CHECK(xiaotai_contacts_source_name(2) == NULL);
}

/* Names longer than a contact's name are cut at a character boundary. */
static void long_names(void)
{
    char text[600];
    /* 30 three-byte characters: 90 bytes, cut to 21 characters (63 bytes). */
    char name[91];
    for (size_t i = 0; i < 30; ++i) memcpy(name + 3 * i, "\xe4\xb8\xad", 3);
    name[90] = '\0';
    snprintf(text, sizeof text, "{\"code\":200,\"data\":{\"contacts\":[{\"type\":\"voip\",\"device_id\":\"w\",\"name\":\"%s\"}]}}",
             name);
    xiaotai_contact_t storage[1];
    xiaotai_contacts_t book;
    CHECK(xiaotai_contacts_init(&book, storage, 1) == XIAOTAI_OK);
    CHECK(load(&book, text) == XIAOTAI_OK && book.count == 1);
    CHECK(strlen(storage[0].name) == 63 && !memcmp(storage[0].name, name, 63));
}

static void saturated_counts(void)
{
    const char prefix[] = "{\"code\":200,\"data\":{\"contacts\":[";
    const char item[] = "{\"type\":\"device\",\"device_id\":\"extra\"},";
    const size_t repeats = (size_t)UINT16_MAX + 1;
    char *text = malloc(sizeof prefix + repeats * (sizeof item - 1) + 4);
    CHECK(text);
    strcpy(text, prefix);
    char *at = text + sizeof prefix - 1;
    for (size_t i = 0; i < repeats; ++i) {
        memcpy(at, item, sizeof item - 1);
        at += sizeof item - 1;
    }
    strcpy(at, "0]}}");
    xiaotai_cloud_service_contact one;
    xiaotai_cloud_contacts list;
    CHECK(!xiaotai_cloud_contacts_decode(text, strlen(text), &one, 1, &list));
    CHECK(list.count == 1 && list.skipped == UINT16_MAX && !list.dropped);
    free(text);
}

static void imports(void)
{
    xiaotai_cloud_service_contact items[3];
    xiaotai_cloud_contacts list;
    xiaotai_contact_t storage[3];
    xiaotai_contacts_t book;
    CHECK(!xiaotai_contacts_init(&book, storage, 3));
    CHECK(!xiaotai_cloud_contacts_decode(LIST, sizeof LIST - 1, items, 3, &list));
    CHECK(list.items == items && list.count == 3 && list.devices == 3 && list.wechat == 2);
    CHECK(list.skipped == 8 && list.dropped == 2);
    CHECK(!xiaotai_contacts_import(&book, &list) && book.revision == 1);
    CHECK(book.count == 3 && book.skipped == 8 && book.dropped == 2);
    CHECK(!strcmp(storage[0].id, "dev-kitchen") && !strcmp(storage[1].id, "wx-alice"));
    CHECK(!strcmp(storage[2].id, "dev-study") && storage[0].online);
    strcpy(items[0].name, "changed");
    list.count++;
    CHECK(xiaotai_contacts_import(&book, &list) == XIAOTAI_ERR_INVALID_SIZE);
    list.count--;
    list.devices--;
    CHECK(xiaotai_contacts_import(&book, &list) == XIAOTAI_ERR_INVALID_ARG);
    list.devices++;
    items[2] = items[0];
    CHECK(xiaotai_contacts_import(&book, &list) == XIAOTAI_ERR_INVALID_ARG);
    items[2].id[0] = 0;
    CHECK(xiaotai_contacts_import(&book, &list) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(book.revision == 1 && !strcmp(storage[0].name, "Kitchen") && !strcmp(storage[2].id, "dev-study"));
    CHECK(xiaotai_cloud_contacts_decode("{}", 2, items, 3, &list) == XIAOTAI_ERR_INVALID_RESPONSE);
    CHECK(!list.items && !list.count && !list.devices && !list.skipped && !list.dropped);
    CHECK(xiaotai_cloud_contacts_decode("", 0, items, 65536, &list) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(!xiaotai_contacts_import(&book, &list) && !book.count && book.revision == 2);
}

int main(void)
{
    imports();
    saturated_counts();
    reads_the_list();
    refused_lists();
    edits();
    long_names();
    puts("core_contacts: list, sources, ids, numbers, callers and names; malformed lists and entries refused");
    return 0;
}
