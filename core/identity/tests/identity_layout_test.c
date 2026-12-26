// SPDX-License-Identifier: MIT
// Replaces legacy: tests/regression/test_station_identity.py
// Replaces legacy: tests/regression/test_runtime_config.py
/* Both storage layouts as deployed firmware wrote them: the four states and
 * every boundary length of a read at engine init, storage failures, the
 * classifiers' handling of results the host storage cannot produce, and the
 * exact operations of a save and an erase (order, keys, record bytes),
 * applied to storage and read back, including the prefix a power loss leaves.
 * Ported from tests/regression/test_runtime_config.py (entry order, optional
 * client_id, failures, zeroed results) and the identity parts of the C3
 * platform network code. */
#include "identity_test.h"

#define STRINGS "tirtc_cfg"

static const xiaotai_identity_config_t k_record = {
    .layout = XIAOTAI_IDENTITY_LAYOUT_RECORD, .space = "xmini", .fingerprint = XIAOTAI_FINGERPRINT_LOWER_COLON};

static void check_not_loaded(void)
{
    xiaotai_identity_t out;
    memset(&out, 0xA5, sizeof(out));
    CHECK(xiaotai_identity_get(&out) == XIAOTAI_ERR_NOT_FOUND);
    const uint8_t *bytes = (const uint8_t *)&out;
    for (size_t i = 0; i < sizeof(out); ++i) CHECK(bytes[i] == 0U);
    char id[8] = "x";
    CHECK(xiaotai_identity_device_id(id, sizeof(id)) == XIAOTAI_ERR_NOT_FOUND && id[0] == '\0');
}

static void check_loaded(const char *device_id, const char *key, const char *client_id)
{
    CHECK(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    xiaotai_identity_t out;
    CHECK(xiaotai_identity_get(&out) == XIAOTAI_OK);
    CHECK(strcmp(out.device_id, device_id) == 0);
    CHECK(strcmp(out.device_key, key) == 0);
    CHECK(strcmp(out.client_id, client_id) == 0);
    xiaotai_identity_wipe(&out, sizeof(out));
}

static void store_strings(const char *id, const char *secret, const char *client)
{
    if (id) test_set_str(STRINGS, "device_id", id);
    if (secret) test_set_str(STRINGS, "secret", secret);
    if (client) test_set_str(STRINGS, "client_id", client);
}

static xiaotai_identity_state_t load_strings(const char *id, const char *secret, const char *client)
{
    test_clear();
    store_strings(id, secret, client);
    return test_load(NULL);
}

static void strings_reads(void)
{
    char a[300], b[300], c[300];

    /* Never bound, and a namespace with unrelated entries only. */
    CHECK(load_strings(NULL, NULL, NULL) == XIAOTAI_IDENTITY_ABSENT);
    check_not_loaded();
    xiaotai_identity_stats_t stats;
    xiaotai_identity_stats(&stats);
    CHECK(stats.loads == 1U && stats.load_failures == 0U);
    test_clear();
    test_set_str(STRINGS, "other", "x");
    test_set_str("xmini", "device_id", "elsewhere");
    test_set_str("xmini", "secret", "elsewhere");
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_ABSENT);

    /* Complete, with and without the optional client id. */
    CHECK(load_strings("test-id", "test-secret", "test-client") == XIAOTAI_IDENTITY_VALID);
    check_loaded("test-id", "test-secret", "test-client");
    char id[8];
    CHECK(xiaotai_identity_device_id(id, 7) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(xiaotai_identity_device_id(id, 8) == XIAOTAI_OK && strcmp(id, "test-id") == 0);
    CHECK(load_strings("test-id", "test-secret", NULL) == XIAOTAI_IDENTITY_VALID);
    check_loaded("test-id", "test-secret", "");
    CHECK(load_strings("test-id", "test-secret", "") == XIAOTAI_IDENTITY_VALID);
    check_loaded("test-id", "test-secret", "");

    /* Boundary lengths: 64 / 256 / 64 characters are the most deployed
     * firmware stores; one more is out of range and reads as unbound. */
    CHECK(load_strings(test_text(a, 64, 'd'), test_text(b, 256, 'k'), test_text(c, 64, 'c')) ==
          XIAOTAI_IDENTITY_VALID);
    check_loaded(a, b, c);
    CHECK(load_strings(test_text(a, 65, 'd'), "k", NULL) == XIAOTAI_IDENTITY_INCOMPLETE);
    check_not_loaded();
    CHECK(load_strings("d", test_text(b, 257, 'k'), NULL) == XIAOTAI_IDENTITY_INCOMPLETE);
    check_not_loaded();
    CHECK(load_strings("d", "k", test_text(c, 65, 'c')) == XIAOTAI_IDENTITY_INCOMPLETE);
    check_not_loaded();
    CHECK(load_strings("", "k", NULL) == XIAOTAI_IDENTITY_INCOMPLETE);
    CHECK(load_strings("d", "", NULL) == XIAOTAI_IDENTITY_INCOMPLETE);
    CHECK(load_strings("d", "k", NULL) == XIAOTAI_IDENTITY_VALID);
    check_loaded("d", "k", "");

    /* Half a set, as a power loss in a save leaves it: never a partial identity. */
    CHECK(load_strings("test-id", NULL, "test-client") == XIAOTAI_IDENTITY_INCOMPLETE);
    check_not_loaded();
    CHECK(load_strings(NULL, "test-secret", NULL) == XIAOTAI_IDENTITY_INCOMPLETE);
    check_not_loaded();

    /* An entry of another type is not there (typed like NVS). */
    test_clear();
    CHECK(xiaotai_kv_set(STRINGS, "device_id", "test-id", 8, WAIT_MS) == XIAOTAI_OK);
    test_set_str(STRINGS, "secret", "test-secret");
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_INCOMPLETE);
    test_clear();
    CHECK(xiaotai_kv_set(STRINGS, "device_id", "test-id", 8, WAIT_MS) == XIAOTAI_OK);
    CHECK(xiaotai_kv_set(STRINGS, "secret", "test-secret", 12, WAIT_MS) == XIAOTAI_OK);
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_ABSENT);

    /* Storage failures: unreadable (nothing may overwrite it), counted, not an
     * init failure; an unreadable WAL probe overrides storage_error_unbound. */
    const xiaotai_err_t failures[] = {XIAOTAI_ERR_TIMEOUT, XIAOTAI_FAIL, XIAOTAI_ERR_NO_MEM, 0x1105};
    for (size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
        test_clear();
        store_strings("test-id", "test-secret", "test-client");
        xiaotai_kv_host_fail(failures[i]);
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_UNREADABLE);
        check_not_loaded();
        xiaotai_identity_stats(&stats);
        CHECK(stats.loads == 0U && stats.load_failures == 1U);
        const xiaotai_identity_config_t unbound = {.storage_error_unbound = true};
        /* Failed WAL probe must not allow an unsigned first bind. */
        CHECK(test_load(&unbound) == XIAOTAI_IDENTITY_UNREADABLE);
        check_not_loaded();
        xiaotai_kv_host_fail(XIAOTAI_OK);
        /* Nothing was erased or rewritten: once storage works the identity is there. */
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
        check_loaded("test-id", "test-secret", "test-client");
    }
    /* The option changes storage failures only: the shapes stay as they are. */
    const xiaotai_identity_config_t unbound = {.storage_error_unbound = true};
    test_clear();
    store_strings("test-id", "test-secret", NULL);
    CHECK(test_load(&unbound) == XIAOTAI_IDENTITY_VALID);
    test_clear();
    CHECK(test_load(&unbound) == XIAOTAI_IDENTITY_ABSENT);
}

/* The record 2.x keeps since v1.2.0 in place of the three entries, written out
 * byte by byte: uint32 version, device_id[65], secret[257], client_id[65] and
 * one byte of padding. */
static size_t make_versioned(uint8_t record[400], uint8_t version, const char *id, const char *secret,
                             const char *client)
{
    memset(record, 0, 400);
    record[0] = version;
    memcpy(record + 4, id, strlen(id));
    memcpy(record + 69, secret, strlen(secret));
    memcpy(record + 326, client, strlen(client));
    return 392U;
}

static void store_versioned(const void *record, size_t size)
{
    CHECK(xiaotai_kv_set(STRINGS, "identity_v1", record, size, WAIT_MS) == XIAOTAI_OK);
}

static void versioned_reads(void)
{
    char a[300], b[300], c[300];
    uint8_t record[400];

    /* A device bound by 2.x: only the record is there. */
    test_clear();
    store_versioned(record, make_versioned(record, 1, "2x-id", "2x-secret", "2x-client"));
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
    check_loaded("2x-id", "2x-secret", "2x-client");
    /* Reading leaves it as it was, so 2.x still finds it after a rollback. */
    uint8_t kept[400];
    size_t size = sizeof(kept);
    CHECK(xiaotai_kv_get(STRINGS, "identity_v1", kept, &size, WAIT_MS) == XIAOTAI_OK);
    CHECK(size == 392U && memcmp(kept, record, size) == 0);

    test_clear();
    store_versioned(record, make_versioned(record, 1, test_text(a, 64, 'd'), test_text(b, 256, 'k'),
                                           test_text(c, 64, 'c')));
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
    check_loaded(a, b, c);
    test_clear();
    store_versioned(record, make_versioned(record, 1, "2x-id", "2x-secret", ""));
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
    check_loaded("2x-id", "2x-secret", "");

    /* 2.x lost power while it retired the entries: the record holds the set. */
    for (size_t left = 0; left < 2; ++left) {
        test_clear();
        store_strings(NULL, left == 0 ? "2x-secret" : NULL, "2x-client");
        store_versioned(record, make_versioned(record, 1, "2x-id", "2x-secret", "2x-client"));
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
        check_loaded("2x-id", "2x-secret", "2x-client");
    }
    /* Bound by 2.x, then bound again by firmware that writes the strings and
     * leaves the record (0.5.x): the complete strings are the later binding,
     * also with the empty client id that firmware writes, and whatever the
     * record holds. */
    for (size_t kind = 0; kind < 4; ++kind) {
        const char *client = kind == 1 ? "" : "new-client";
        test_clear();
        store_strings("new-id", "new-secret", client);
        store_versioned(record, make_versioned(record, kind == 2 ? 2 : 1, "2x-id", "2x-secret", "2x-client"));
        if (kind == 3) xiaotai_kv_host_fail_key("identity_v1", XIAOTAI_ERR_TIMEOUT);
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
        check_loaded("new-id", "new-secret", client);
        xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
    }
    /* Strings that cannot be read may be that later binding: the record must
     * not stand in for them. */
    static const char *const unread[] = {"device_id", "secret", "client_id"};
    for (size_t i = 0; i < sizeof(unread) / sizeof(unread[0]); ++i) {
        test_clear();
        store_strings("new-id", "new-secret", "new-client");
        store_versioned(record, make_versioned(record, 1, "2x-id", "2x-secret", "2x-client"));
        xiaotai_kv_host_fail_key(unread[i], XIAOTAI_ERR_TIMEOUT);
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_UNREADABLE);
        check_not_loaded();
        xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
    }
    /* Three strings of which one is empty or too long are no binding: the
     * record counts. */
    const struct { const char *id, *secret, *client; } invalid[] = {
        {"", "new-secret", "new-client"},
        {test_text(a, 65, 'd'), "new-secret", "new-client"},
        {"new-id", "", "new-client"},
        {"new-id", test_text(b, 257, 'k'), "new-client"},
        {"new-id", "new-secret", test_text(c, 65, 'c')},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        test_clear();
        store_strings(invalid[i].id, invalid[i].secret, invalid[i].client);
        store_versioned(record, make_versioned(record, 1, "2x-id", "2x-secret", "2x-client"));
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
        check_loaded("2x-id", "2x-secret", "2x-client");
    }

    /* Unknown versions and malformed fields are unbound, as in 2.x, and cannot
     * expose older strings. */
    for (size_t bad = 0; bad < 7; ++bad) {
        size = make_versioned(record, 1, "2x-id", "2x-secret", "2x-client");
        if (bad == 0) record[0] = 2;
        if (bad == 1) record[3] = 1;
        if (bad == 2) memset(record + 4, 'd', 65);
        if (bad == 3) memset(record + 69, 'k', 257);
        if (bad == 4) memset(record + 326, 'c', 65);
        if (bad == 5) record[4] = 0;
        if (bad == 6) record[69] = 0;
        test_clear();
        store_strings("stale", "stale-secret", NULL);
        store_versioned(record, size);
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_INCOMPLETE);
        check_not_loaded();
    }
    (void)make_versioned(record, 1, "2x-id", "2x-secret", "2x-client");
    const size_t sizes[] = {391U, 393U, 322U};
    for (size_t i = 0; i < 3; ++i) {
        test_clear();
        store_versioned(record, sizes[i]);
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_INCOMPLETE);
        check_not_loaded();
    }

    test_clear();
    store_strings("stale", "stale-secret", NULL);
    test_set_str(STRINGS, "identity_v1", "wrong-type");
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_INCOMPLETE);
    check_not_loaded();

    /* A storage failure is not "unbound": nothing may overwrite the binding. */
    test_clear();
    store_versioned(record, make_versioned(record, 1, "2x-id", "2x-secret", "2x-client"));
    xiaotai_kv_host_fail_key("identity_v1", XIAOTAI_ERR_TIMEOUT);
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_UNREADABLE);
    check_not_loaded();
    xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
    check_loaded("2x-id", "2x-secret", "2x-client");
}

/* Binding again or unbinding here must not leave the 2.x record behind: it
 * would bring the old binding back, here or after a rollback to 2.x. */
static void versioned_operations(void)
{
    xiaotai_identity_t identity = {.device_id = "new-id", .device_key = "new-secret", .client_id = "new-client"};
    uint8_t record[XIAOTAI_IDENTITY_RECORD_BYTES], versioned[400];
    xiaotai_kv_op_t ops[XIAOTAI_IDENTITY_OPS_MAX];
    test_clear();
    CHECK(xiaotai_identity_configure(NULL) == XIAOTAI_OK);

    /* Every prefix of a save is the identity before or the new one, which
     * counts from its third string on. */
    const size_t saves = xiaotai_identity_layout_save_ops(xiaotai_identity_settings(), &identity, record, ops);
    for (size_t applied = 1; applied <= saves; ++applied) {
        test_clear();
        store_versioned(versioned, make_versioned(versioned, 1, "2x-id", "2x-secret", "2x-client"));
        CHECK(xiaotai_kv_commit(STRINGS, ops, applied, WAIT_MS) == XIAOTAI_OK);
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
        if (applied < 3) check_loaded("2x-id", "2x-secret", "2x-client");
        else check_loaded("new-id", "new-secret", "new-client");
    }
    size_t size = sizeof(versioned);
    CHECK(xiaotai_kv_get(STRINGS, "identity_v1", versioned, &size, WAIT_MS) == XIAOTAI_ERR_NOT_FOUND);

    /* A damaged record is no dead end: binding again replaces it, and until
     * the new strings are complete the device stays unbound. */
    for (size_t applied = 1; applied <= saves; ++applied) {
        test_clear();
        store_versioned(versioned, make_versioned(versioned, 2, "2x-id", "2x-secret", "2x-client"));
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_INCOMPLETE);
        CHECK(xiaotai_identity_layout_save_ops(xiaotai_identity_settings(), &identity, record, ops) == saves);
        CHECK(xiaotai_kv_commit(STRINGS, ops, applied, WAIT_MS) == XIAOTAI_OK);
        CHECK(test_load(NULL) == (applied < 3 ? XIAOTAI_IDENTITY_INCOMPLETE : XIAOTAI_IDENTITY_VALID));
        if (applied >= 3) check_loaded("new-id", "new-secret", "new-client");
    }

    /* An erase cut short never brings the older binding back: the record goes
     * first, then the current binding falls apart. */
    const size_t erases = xiaotai_identity_layout_erase_ops(xiaotai_identity_settings(), ops);
    for (size_t applied = 1; applied <= erases; ++applied) {
        test_clear();
        store_strings("new-id", "new-secret", "new-client");
        store_versioned(versioned, make_versioned(versioned, 1, "2x-id", "2x-secret", "2x-client"));
        CHECK(xiaotai_kv_commit(STRINGS, ops, applied, WAIT_MS) == XIAOTAI_OK);
        CHECK(test_load(NULL) == (applied == 1   ? XIAOTAI_IDENTITY_VALID
                                  : applied == 2 ? XIAOTAI_IDENTITY_INCOMPLETE
                                                 : XIAOTAI_IDENTITY_ABSENT));
        if (applied == 1) check_loaded("new-id", "new-secret", "new-client");
        else check_not_loaded();
    }
    CHECK(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
    test_clear();
    store_versioned(versioned, make_versioned(versioned, 1, "2x-id", "2x-secret", "2x-client"));
    CHECK(xiaotai_kv_commit(STRINGS, ops, erases, WAIT_MS) == XIAOTAI_OK);
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_ABSENT);
}

static void strings_read_failures(void)
{
    static const char *const failed_keys[] = {NULL, "device_id", "secret", "client_id"};
    test_clear();
    store_strings("test-id", "test-secret", "test-client");
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
    for (size_t i = 0; i < sizeof(failed_keys) / sizeof(failed_keys[0]); ++i) {
        xiaotai_kv_host_counts_t before, after;
        xiaotai_kv_host_counts(&before);
        if (failed_keys[i]) xiaotai_kv_host_fail_key(failed_keys[i], XIAOTAI_ERR_TIMEOUT);
        else xiaotai_kv_host_fail(XIAOTAI_ERR_TIMEOUT);

        xiaotai_identity_t attempt;
        memset(&attempt, 0xA5, sizeof(attempt));
        xiaotai_identity_state_t state = XIAOTAI_IDENTITY_VALID;
        CHECK(xiaotai_identity_layout_read(xiaotai_identity_settings(), &attempt, &state) == XIAOTAI_ERR_TIMEOUT);
        CHECK(state == XIAOTAI_IDENTITY_UNREADABLE);
        for (size_t n = 0; n < sizeof(attempt); ++n) CHECK(((const uint8_t *)&attempt)[n] == 0);
        xiaotai_kv_host_counts(&after);
        CHECK(after.writes == before.writes && after.commits == before.commits);
        CHECK(after.opens - before.opens == after.closes - before.closes + (failed_keys[i] == NULL));

        xiaotai_kv_host_fail(XIAOTAI_OK);
        xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
        CHECK(xiaotai_identity_layout_read(xiaotai_identity_settings(), &attempt, &state) == XIAOTAI_OK);
        CHECK(state == XIAOTAI_IDENTITY_VALID && !strcmp(attempt.device_id, "test-id") &&
              !strcmp(attempt.device_key, "test-secret") && !strcmp(attempt.client_id, "test-client"));
        xiaotai_identity_wipe(&attempt, sizeof(attempt));
    }
}

/* Results the host storage cannot produce on its own. */
static void strings_classifier(void)
{
    xiaotai_identity_t identity;
    xiaotai_identity_state_t state = XIAOTAI_IDENTITY_VALID;
    memset(&identity, 0x5A, sizeof(identity));
    CHECK(xiaotai_identity_classify_strings(XIAOTAI_FAIL, XIAOTAI_ERR_NOT_FOUND, XIAOTAI_ERR_NOT_FOUND, &identity,
                                            &state) == XIAOTAI_FAIL);
    CHECK(state == XIAOTAI_IDENTITY_UNREADABLE);
    const uint8_t *bytes = (const uint8_t *)&identity;
    for (size_t i = 0; i < sizeof(identity); ++i) CHECK(bytes[i] == 0U);

    /* The first failure in entry order is reported. */
    CHECK(xiaotai_identity_classify_strings(XIAOTAI_ERR_NOT_FOUND, XIAOTAI_ERR_TIMEOUT, XIAOTAI_ERR_NO_MEM, &identity,
                                            &state) == XIAOTAI_ERR_TIMEOUT);
    CHECK(state == XIAOTAI_IDENTITY_UNREADABLE);

    /* Required entries fine, the client id read failed in storage. */
    memset(&identity, 0, sizeof(identity));
    strcpy(identity.device_id, "id");
    strcpy(identity.device_key, "key");
    CHECK(xiaotai_identity_classify_strings(XIAOTAI_OK, XIAOTAI_OK, XIAOTAI_FAIL, &identity, &state) == XIAOTAI_FAIL);
    CHECK(state == XIAOTAI_IDENTITY_UNREADABLE && identity.device_id[0] == '\0');

    /* The client id result does not count while a required entry is out of
     * range (the reader does not read it then). */
    memset(&identity, 0, sizeof(identity));
    strcpy(identity.device_key, "key");
    CHECK(xiaotai_identity_classify_strings(XIAOTAI_ERR_INVALID_SIZE, XIAOTAI_OK, XIAOTAI_ERR_TIMEOUT, &identity,
                                            &state) == XIAOTAI_OK);
    CHECK(state == XIAOTAI_IDENTITY_INCOMPLETE);

    /* Unterminated client id: out of range. */
    memset(&identity, 0, sizeof(identity));
    strcpy(identity.device_id, "id");
    strcpy(identity.device_key, "key");
    memset(identity.client_id, 'c', sizeof(identity.client_id));
    CHECK(xiaotai_identity_classify_strings(XIAOTAI_OK, XIAOTAI_OK, XIAOTAI_OK, &identity, &state) == XIAOTAI_OK);
    CHECK(state == XIAOTAI_IDENTITY_INCOMPLETE && identity.client_id[0] == '\0');

    /* VALID leaves nothing behind a terminator. */
    memset(&identity, 'z', sizeof(identity));
    strcpy(identity.device_id, "id");
    strcpy(identity.device_key, "key");
    strcpy(identity.client_id, "cl");
    CHECK(xiaotai_identity_classify_strings(XIAOTAI_OK, XIAOTAI_OK, XIAOTAI_OK, &identity, &state) == XIAOTAI_OK);
    CHECK(state == XIAOTAI_IDENTITY_VALID);
    for (size_t i = 3; i < sizeof(identity.device_id); ++i) CHECK(identity.device_id[i] == '\0');
    for (size_t i = 4; i < sizeof(identity.device_key); ++i) CHECK(identity.device_key[i] == '\0');
    for (size_t i = 3; i < sizeof(identity.client_id); ++i) CHECK(identity.client_id[i] == '\0');

    /* Record: a storage failure is reported, a wrong size or type is a shape. */
    CHECK(xiaotai_identity_classify_record(XIAOTAI_ERR_TIMEOUT, NULL, 0, &identity, &state) == XIAOTAI_ERR_TIMEOUT);
    CHECK(state == XIAOTAI_IDENTITY_UNREADABLE);
    CHECK(xiaotai_identity_classify_record(XIAOTAI_ERR_INVALID_SIZE, NULL, 400, &identity, &state) == XIAOTAI_OK);
    CHECK(state == XIAOTAI_IDENTITY_UNREADABLE);
    CHECK(xiaotai_identity_classify_record(XIAOTAI_ERR_INVALID_ARG, NULL, 0, &identity, &state) == XIAOTAI_OK);
    CHECK(state == XIAOTAI_IDENTITY_UNREADABLE);
    CHECK(xiaotai_identity_classify_record(XIAOTAI_ERR_NOT_FOUND, NULL, 0, &identity, &state) == XIAOTAI_OK);
    CHECK(state == XIAOTAI_IDENTITY_ABSENT);
}

/* A record as deployed firmware writes it: device_id[65] then device_key[257]. */
static void make_record(uint8_t record[XIAOTAI_IDENTITY_RECORD_BYTES], const char *id, const char *key)
{
    memset(record, 0, XIAOTAI_IDENTITY_RECORD_BYTES);
    memcpy(record, id, strlen(id));
    memcpy(record + 65, key, strlen(key));
}

static xiaotai_identity_state_t load_record(const void *data, size_t size)
{
    test_clear();
    /* Other owners' entries share the namespace. */
    CHECK(xiaotai_kv_set("xmini", "wifi", "ssid", 5, WAIT_MS) == XIAOTAI_OK);
    if (data) CHECK(xiaotai_kv_set("xmini", "identity", data, size, WAIT_MS) == XIAOTAI_OK);
    return test_load(&k_record);
}

static void record_reads(void)
{
    char a[300], b[300];
    uint8_t record[XIAOTAI_IDENTITY_RECORD_BYTES + 1];

    /* The record layout has no default namespace. */
    test_reset();
    const xiaotai_identity_config_t no_space = {.layout = XIAOTAI_IDENTITY_LAYOUT_RECORD};
    CHECK(xiaotai_identity_configure(&no_space) == XIAOTAI_ERR_INVALID_ARG);

    CHECK(load_record(NULL, 0) == XIAOTAI_IDENTITY_ABSENT);
    check_not_loaded();

    make_record(record, "dev-1", "key-1");
    CHECK(load_record(record, XIAOTAI_IDENTITY_RECORD_BYTES) == XIAOTAI_IDENTITY_VALID);
    check_loaded("dev-1", "key-1", "");
    make_record(record, test_text(a, 64, 'd'), test_text(b, 256, 'k'));
    CHECK(load_record(record, XIAOTAI_IDENTITY_RECORD_BYTES) == XIAOTAI_IDENTITY_VALID);
    check_loaded(a, b, "");

    /* Wrong shapes: unreadable, never overwritten. */
    make_record(record, "dev-1", "key-1");
    CHECK(load_record(record, XIAOTAI_IDENTITY_RECORD_BYTES - 1) == XIAOTAI_IDENTITY_UNREADABLE);
    check_not_loaded();
    CHECK(load_record(record, XIAOTAI_IDENTITY_RECORD_BYTES + 1) == XIAOTAI_IDENTITY_UNREADABLE);
    memset(record, 'd', 65);
    CHECK(load_record(record, XIAOTAI_IDENTITY_RECORD_BYTES) == XIAOTAI_IDENTITY_UNREADABLE);
    make_record(record, "dev-1", "");
    memset(record + 65, 'k', 257);
    CHECK(load_record(record, XIAOTAI_IDENTITY_RECORD_BYTES) == XIAOTAI_IDENTITY_UNREADABLE);
    make_record(record, "", "key-1");
    CHECK(load_record(record, XIAOTAI_IDENTITY_RECORD_BYTES) == XIAOTAI_IDENTITY_UNREADABLE);
    make_record(record, "dev-1", "");
    CHECK(load_record(record, XIAOTAI_IDENTITY_RECORD_BYTES) == XIAOTAI_IDENTITY_UNREADABLE);

    /* A string entry of that name is another type: a shape too, not an absent
     * record, also where a storage failure permits binding again. */
    xiaotai_identity_config_t rebinds = k_record;
    rebinds.storage_error_unbound = true;
    test_clear();
    test_set_str("xmini", "identity", "dev-1");
    CHECK(test_load(&k_record) == XIAOTAI_IDENTITY_UNREADABLE);
    CHECK(test_load(&rebinds) == XIAOTAI_IDENTITY_UNREADABLE);

    /* Storage failure. */
    make_record(record, "dev-1", "key-1");
    test_clear();
    CHECK(xiaotai_kv_set("xmini", "identity", record, XIAOTAI_IDENTITY_RECORD_BYTES, WAIT_MS) == XIAOTAI_OK);
    xiaotai_kv_host_fail(XIAOTAI_ERR_TIMEOUT);
    CHECK(test_load(&k_record) == XIAOTAI_IDENTITY_UNREADABLE);
    xiaotai_kv_host_fail(XIAOTAI_OK);
    CHECK(test_load(&k_record) == XIAOTAI_IDENTITY_VALID);

    /* Another product's namespace, same layout. */
    test_clear();
    CHECK(xiaotai_kv_set("voip_demo", "identity", record, XIAOTAI_IDENTITY_RECORD_BYTES, WAIT_MS) == XIAOTAI_OK);
    const xiaotai_identity_config_t other = {.layout = XIAOTAI_IDENTITY_LAYOUT_RECORD, .space = "voip_demo"};
    CHECK(test_load(&other) == XIAOTAI_IDENTITY_VALID);
    check_loaded("dev-1", "key-1", "");
    CHECK(test_load(&k_record) == XIAOTAI_IDENTITY_ABSENT);
}

static void strings_operations(void)
{
    xiaotai_identity_t identity = {.device_id = "test-id", .device_key = "test-secret", .client_id = "test-client"};
    uint8_t record[XIAOTAI_IDENTITY_RECORD_BYTES];
    xiaotai_kv_op_t ops[XIAOTAI_IDENTITY_OPS_MAX];

    test_clear();
    CHECK(xiaotai_identity_configure(NULL) == XIAOTAI_OK);
    const xiaotai_identity_settings_t *settings = xiaotai_identity_settings();
    CHECK(strcmp(settings->space, "tirtc_cfg") == 0);

    /* Deployed order: device_id, secret, client_id, then the obsolete entries. */
    CHECK(xiaotai_identity_layout_save_ops(settings, &identity, record, ops) == 5U);
    CHECK(ops[0].kind == XIAOTAI_KV_OP_SET_STR && strcmp(ops[0].key, "device_id") == 0 &&
          strcmp(ops[0].data, "test-id") == 0);
    CHECK(ops[1].kind == XIAOTAI_KV_OP_SET_STR && strcmp(ops[1].key, "secret") == 0 &&
          strcmp(ops[1].data, "test-secret") == 0);
    CHECK(ops[2].kind == XIAOTAI_KV_OP_SET_STR && strcmp(ops[2].key, "client_id") == 0 &&
          strcmp(ops[2].data, "test-client") == 0);
    CHECK(ops[3].kind == XIAOTAI_KV_OP_ERASE && strcmp(ops[3].key, "endpoint") == 0);
    CHECK(ops[4].kind == XIAOTAI_KV_OP_ERASE && strcmp(ops[4].key, "identity_v1") == 0);

    /* Applied: read back complete; the obsolete entry is gone. */
    test_set_str(STRINGS, "endpoint", "https://old.example");
    CHECK(xiaotai_kv_commit(STRINGS, ops, 5, WAIT_MS) == XIAOTAI_OK);
    char text[64];
    CHECK(xiaotai_kv_get_str(STRINGS, "endpoint", text, sizeof(text), WAIT_MS) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
    check_loaded("test-id", "test-secret", "test-client");

    /* An empty client id is still written (deployed firmware always wrote it). */
    strcpy(identity.client_id, "");
    CHECK(xiaotai_identity_layout_save_ops(settings, &identity, record, ops) == 5U);
    CHECK(ops[2].kind == XIAOTAI_KV_OP_SET_STR && strcmp(ops[2].data, "") == 0);
    strcpy(identity.client_id, "test-client");

    /* Every prefix a power loss can leave reads as unbound or as the new identity. */
    for (size_t applied = 1; applied <= 5; ++applied) {
        test_clear();
        CHECK(xiaotai_identity_layout_save_ops(xiaotai_identity_settings(), &identity, record, ops) == 5U);
        CHECK(xiaotai_kv_commit(STRINGS, ops, applied, WAIT_MS) == XIAOTAI_OK);
        const xiaotai_identity_state_t state = test_load(NULL);
        if (applied == 1) {
            CHECK(state == XIAOTAI_IDENTITY_INCOMPLETE);
        } else {
            CHECK(state == XIAOTAI_IDENTITY_VALID);
            check_loaded("test-id", "test-secret", applied == 2 ? "" : "test-client");
        }
    }

    /* Erase: the record of 2.x, the three entries and the obsolete one, by name; a later owner's
     * entry in the namespace stays. */
    test_clear();
    store_strings("test-id", "test-secret", "test-client");
    test_set_str(STRINGS, "endpoint", "https://old.example");
    test_set_str(STRINGS, "other", "kept");
    CHECK(xiaotai_identity_layout_erase_ops(xiaotai_identity_settings(), ops) == 6U);
    const char *erased[] = {"identity_v1", "device_id", "secret", "client_id", "endpoint", "rebind_wal"};
    for (size_t i = 0; i < 6; ++i) CHECK(ops[i].kind == XIAOTAI_KV_OP_ERASE && strcmp(ops[i].key, erased[i]) == 0);
    CHECK(xiaotai_kv_commit(STRINGS, ops, 6, WAIT_MS) == XIAOTAI_OK);
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_ABSENT);
    for (size_t i = 0; i < 5; ++i) {
        CHECK(xiaotai_kv_get_str(STRINGS, erased[i], text, sizeof(text), WAIT_MS) == XIAOTAI_ERR_NOT_FOUND);
    }
    CHECK(xiaotai_kv_get_str(STRINGS, "other", text, sizeof(text), WAIT_MS) == XIAOTAI_OK && strcmp(text, "kept") == 0);
}

static void record_operations(void)
{
    xiaotai_identity_t identity = {.device_id = "dev-1", .device_key = "key-1", .client_id = "ignored"};
    uint8_t record[XIAOTAI_IDENTITY_RECORD_BYTES];
    uint8_t expected[XIAOTAI_IDENTITY_RECORD_BYTES];
    xiaotai_kv_op_t ops[XIAOTAI_IDENTITY_OPS_MAX];

    test_clear();
    CHECK(xiaotai_identity_configure(&k_record) == XIAOTAI_OK);
    memset(record, 0xEE, sizeof(record));
    CHECK(xiaotai_identity_layout_save_ops(xiaotai_identity_settings(), &identity, record, ops) == 1U);
    CHECK(ops[0].kind == XIAOTAI_KV_OP_SET && strcmp(ops[0].key, "identity") == 0 && ops[0].data == record &&
          ops[0].size == 322U);
    make_record(expected, "dev-1", "key-1");
    CHECK(memcmp(record, expected, sizeof(expected)) == 0);

    CHECK(xiaotai_kv_set("xmini", "wifi", "ssid", 5, WAIT_MS) == XIAOTAI_OK);
    CHECK(xiaotai_kv_commit("xmini", ops, 1, WAIT_MS) == XIAOTAI_OK);
    CHECK(test_load(&k_record) == XIAOTAI_IDENTITY_VALID);
    check_loaded("dev-1", "key-1", "");

    /* Erase removes the identity entry only. */
    CHECK(xiaotai_identity_layout_erase_ops(xiaotai_identity_settings(), ops) == 1U);
    CHECK(ops[0].kind == XIAOTAI_KV_OP_ERASE && strcmp(ops[0].key, "identity") == 0);
    CHECK(xiaotai_kv_commit("xmini", ops, 1, WAIT_MS) == XIAOTAI_OK);
    CHECK(test_load(&k_record) == XIAOTAI_IDENTITY_ABSENT);
    char wifi[8];
    size_t size = sizeof(wifi);
    CHECK(xiaotai_kv_get("xmini", "wifi", wifi, &size, WAIT_MS) == XIAOTAI_OK && size == 5U);
}

int main(void)
{
    strings_reads();
    versioned_reads();
    versioned_operations();
    strings_read_failures();
    strings_classifier();
    record_reads();
    strings_operations();
    record_operations();
    test_clear();
    puts("identity_layout: ok");
    return 0;
}
