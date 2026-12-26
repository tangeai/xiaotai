// SPDX-License-Identifier: MIT
// Replaces legacy: tests/regression/test_runtime_config.py
#include <stdatomic.h>

#include "identity_test.h"
#include "first_identity.h"
#include "kv_backend.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port_config.h"

#define SPACE "tirtc_cfg"
#define FAULT XIAOTAI_ERR_TIMEOUT
/* The entries in the order each operation touches them. */
static const char *const save_keys[] = {"device_id", "secret", "client_id", "endpoint", "identity_v1"};
static const char *const erase_keys[] = {"identity_v1", "device_id", "secret", "client_id", "endpoint"};
enum { KEY_COUNT = sizeof(save_keys) / sizeof(save_keys[0]), FAIL_COMMIT = KEY_COUNT + 1 };
static const xiaotai_identity_t before = {
    .device_id = "fixture-prior-id", .device_key = "fixture-prior-key", .client_id = "fixture-prior-client",
};
static const xiaotai_identity_t after = {
    .device_id = "fixture-next-id", .device_key = "fixture-next-key", .client_id = "fixture-next-client",
};

static atomic_bool fail_next_commit;
static atomic_uint commit_attempts;
static atomic_uint fail_at;

xiaotai_err_t __real_xiaotai_kv_backend_commit(xiaotai_kv_handle_t handle);
xiaotai_err_t __wrap_xiaotai_kv_backend_commit(xiaotai_kv_handle_t handle)
{
    if (++commit_attempts == atomic_load(&fail_at)) return FAULT;
    if (atomic_exchange(&fail_next_commit, false)) return FAULT;
    return __real_xiaotai_kv_backend_commit(handle);
}

typedef struct {
    xiaotai_signal_t done;
    xiaotai_err_t error;
    xiaotai_identity_state_t state;
    uint32_t generation;
    unsigned called;
    bool previous_identity;
} completion_t;

static void completed(xiaotai_err_t result, void *ctx)
{
    completion_t *completion = ctx;
    CHECK(!xiaotai_on_owner());
    ++completion->called;
    completion->error = result;
    completion->state = xiaotai_identity_state();
    completion->generation = xiaotai_identity_generation();
    completion->previous_identity = xiaotai_identity_matches(before.device_id, before.device_key);
    xiaotai_signal_give(&completion->done);
}

static void submit(bool erase, completion_t *completion)
{
    const xiaotai_err_t accepted = erase ? xiaotai_identity_erase(completed, completion) :
        xiaotai_identity_save(&after, completed, completion);
    CHECK(accepted == XIAOTAI_OK);
    CHECK(xiaotai_signal_take(&completion->done, WAIT_MS));
    CHECK(xiaotai_kv_flush(WAIT_MS) == XIAOTAI_OK);
    CHECK(completion->called == 1 && !xiaotai_signal_take(&completion->done, 0));
}

static void verify_reloaded(bool erase)
{
    char text[65];
    CHECK(xiaotai_kv_get_str(SPACE, "unrelated", text, sizeof(text), WAIT_MS) == XIAOTAI_OK &&
          !strcmp(text, "keep"));
    CHECK(xiaotai_kv_get_str("other", "device_id", text, sizeof(text), WAIT_MS) == XIAOTAI_OK &&
          !strcmp(text, "other-owner"));
    CHECK(xiaotai_kv_get_str(SPACE, "endpoint", text, sizeof(text), WAIT_MS) == XIAOTAI_ERR_NOT_FOUND);
    size_t size = sizeof(text);
    CHECK(xiaotai_kv_get(SPACE, "identity_v1", text, &size, WAIT_MS) == XIAOTAI_ERR_NOT_FOUND);
    if (erase) {
        for (size_t i = 0; i < KEY_COUNT; ++i) {
            CHECK(xiaotai_kv_get_str(SPACE, erase_keys[i], text, sizeof(text), WAIT_MS) == XIAOTAI_ERR_NOT_FOUND);
        }
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_ABSENT);
    } else {
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
        CHECK(xiaotai_identity_matches(after.device_id, after.device_key));
        CHECK(xiaotai_kv_get_str(SPACE, "client_id", text, sizeof(text), WAIT_MS) == XIAOTAI_OK &&
              !strcmp(text, after.client_id));
    }
}

static void check_failure(bool erase, unsigned stage)
{
    test_clear();
    test_set_str(SPACE, "device_id", before.device_id);
    test_set_str(SPACE, "secret", before.device_key);
    test_set_str(SPACE, "client_id", before.client_id);
    test_set_str(SPACE, "endpoint", "obsolete");
    uint8_t record[392] = {1};
    memcpy(record + 4, before.device_id, 65);
    memcpy(record + 69, before.device_key, 257);
    memcpy(record + 326, before.client_id, 65);
    CHECK(xiaotai_kv_set(SPACE, "identity_v1", record, sizeof(record), WAIT_MS) == XIAOTAI_OK);
    test_set_str(SPACE, "unrelated", "keep");
    test_set_str("other", "device_id", "other-owner");
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
    xiaotai_kv_host_counts_t initial, failed, retried;
    xiaotai_kv_host_counts(&initial);
    const unsigned attempts = atomic_load(&commit_attempts);
    const uint32_t generation = xiaotai_identity_generation();

    if (stage == 0) xiaotai_kv_host_fail(FAULT);
    else if (stage == FAIL_COMMIT) atomic_store(&fail_next_commit, true);
    else xiaotai_kv_host_fail_key((erase ? erase_keys : save_keys)[stage - 1], FAULT);
    completion_t failure = {0};
    CHECK(xiaotai_signal_init(&failure.done) == XIAOTAI_OK);
    submit(erase, &failure);
    CHECK(failure.error == FAULT && failure.generation == generation &&
          failure.state == XIAOTAI_IDENTITY_VALID && failure.previous_identity);
    xiaotai_signal_deinit(&failure.done);
    CHECK(!atomic_load(&fail_next_commit));

    xiaotai_kv_host_counts(&failed);
    CHECK(failed.opens == initial.opens + 1 && failed.closes == initial.closes + (stage != 0));
    CHECK(failed.writes == initial.writes + (stage == FAIL_COMMIT ? (unsigned)KEY_COUNT + erase : stage));
    CHECK(atomic_load(&commit_attempts) == attempts + (stage == FAIL_COMMIT));
    CHECK(failed.commits == initial.commits && failed.erase_alls == initial.erase_alls);

    /* A failed commit does not promise rollback of earlier NVS operations.
     * Verify a healthy retry, not what bytes a failed operation left behind. */
    xiaotai_kv_host_fail(XIAOTAI_OK);
    xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
    completion_t success = {0};
    CHECK(xiaotai_signal_init(&success.done) == XIAOTAI_OK);
    submit(erase, &success);
    CHECK(success.error == XIAOTAI_OK && success.generation != generation && !success.previous_identity);
    CHECK(success.state == (erase ? XIAOTAI_IDENTITY_ABSENT : XIAOTAI_IDENTITY_VALID));
    xiaotai_signal_deinit(&success.done);
    xiaotai_kv_host_counts(&retried);
    CHECK(retried.writes == failed.writes + KEY_COUNT + erase && retried.commits == failed.commits + 1);
    CHECK(retried.erase_alls == failed.erase_alls);
    verify_reloaded(erase);
}

static void check_no_backend_io(const xiaotai_kv_host_counts_t *prior)
{
    xiaotai_kv_host_counts_t current;
    xiaotai_kv_host_counts(&current);
    CHECK(current.opens == prior->opens && current.closes == prior->closes);
    CHECK(current.writes == prior->writes && current.commits == prior->commits &&
          current.erase_alls == prior->erase_alls);
}

static void check_admission(void)
{
    test_clear();
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_ABSENT);
    const uint32_t generation = xiaotai_identity_generation();
    completion_t result = {0};
    CHECK(xiaotai_signal_init(&result.done) == XIAOTAI_OK);

    xiaotai_kv_host_counts_t backend;
    xiaotai_kv_stats_t prior, current;
    xiaotai_kv_host_counts(&backend);
    xiaotai_kv_stats(&prior);
    xiaotai_identity_t invalid = after;
    memset(invalid.client_id, 'c', sizeof(invalid.client_id));
    CHECK(xiaotai_identity_save(&invalid, completed, &result) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_kv_flush(WAIT_MS) == XIAOTAI_OK);
    CHECK(result.called == 0 && !xiaotai_signal_take(&result.done, 0));
    xiaotai_kv_stats(&current);
    CHECK(current.submitted == prior.submitted);
    check_no_backend_io(&backend);

    /* Fill every real, non-coalescing KV slot before testing admission. */
    const xiaotai_kv_op_t filler = {.kind = XIAOTAI_KV_OP_ERASE, .key = "fixture"};
    xiaotai_kv_host_gate(false);
    for (unsigned i = 0; i < XIAOTAI_KV_SLOTS; ++i) {
        CHECK(xiaotai_kv_commit_async("other", &filler, 1, NULL, NULL) == XIAOTAI_OK);
    }
    CHECK(xiaotai_kv_host_wait_held(WAIT_MS));
    xiaotai_kv_host_counts(&backend);
    xiaotai_kv_stats(&prior);
    CHECK(xiaotai_identity_save(&after, completed, &result) == XIAOTAI_ERR_NO_MEM);
    xiaotai_identity_t bytes;
    memset(&bytes, 0xA5, sizeof(bytes));
    xiaotai_identity_state_t state = XIAOTAI_IDENTITY_VALID;
    CHECK(xiaotai_identity_layout_read(xiaotai_identity_settings(), &bytes, &state) == XIAOTAI_ERR_NO_MEM);
    CHECK(state == XIAOTAI_IDENTITY_UNREADABLE);
    for (size_t i = 0; i < sizeof(bytes); ++i) CHECK(((const unsigned char *)&bytes)[i] == 0);
    xiaotai_kv_stats(&current);
    CHECK(current.submitted == prior.submitted && current.full == prior.full + 2);
    check_no_backend_io(&backend);

    xiaotai_kv_host_gate(true);
    CHECK(xiaotai_kv_flush(WAIT_MS) == XIAOTAI_OK);
    CHECK(result.called == 0 && !xiaotai_signal_take(&result.done, 0));
    CHECK(xiaotai_identity_generation() == generation && xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
    xiaotai_signal_deinit(&result.done);
    puts("identity: invalid save and full KV admission reject without I/O or callbacks; failed read clears output");
}

static void check_replacement(void)
{
    for (unsigned fail = 0; fail <= 3; ++fail) {
        test_clear();
        test_set_str(SPACE, "device_id", before.device_id);
        test_set_str(SPACE, "secret", before.device_key);
        test_set_str(SPACE, "client_id", before.client_id);
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
        const uint32_t gen = xiaotai_identity_generation();
        const unsigned start = atomic_load(&commit_attempts);
        CHECK(first_identity_replace(gen, "", after.device_key) == XIAOTAI_ERR_INVALID_ARG);
        CHECK(first_identity_replace(gen + 1, after.device_id, after.device_key) == XIAOTAI_ERR_INVALID_STATE);
        CHECK(!first_identity_hold(before.device_id, before.device_key));
        CHECK(first_identity_recover() == XIAOTAI_ERR_BUSY);
        CHECK(first_identity_replace(gen, after.device_id, after.device_key) == XIAOTAI_ERR_BUSY);
        first_identity_release();
        CHECK(atomic_load(&commit_attempts) == start);
        if (fail) atomic_store(&fail_at, start + fail);
        CHECK(first_identity_replace(gen, after.device_id, after.device_key) == (fail ? FAULT : XIAOTAI_OK));
        if (fail) {
            CHECK(xiaotai_identity_matches(before.device_id, before.device_key));
            CHECK(xiaotai_identity_generation() == gen);
            CHECK(xiaotai_identity_save(&before, NULL, NULL) == XIAOTAI_ERR_INVALID_STATE);
            CHECK(first_identity_replace(gen, before.device_id, before.device_key) == XIAOTAI_ERR_INVALID_STATE);
            if (fail == 2) {
                atomic_store(&fail_next_commit, true);
                CHECK(first_identity_recover() == FAULT);
                CHECK(xiaotai_identity_matches(before.device_id, before.device_key));
                CHECK(xiaotai_identity_generation() == gen);
                CHECK(!first_identity_recover());
            } else {
                completion_t reload = {0};
                CHECK(!xiaotai_signal_init(&reload.done));
                CHECK(!xiaotai_identity_reload(completed, &reload));
                CHECK(xiaotai_signal_take(&reload.done, WAIT_MS) && !reload.error);
                xiaotai_signal_deinit(&reload.done);
            }
            CHECK(atomic_load(&commit_attempts) > start + fail);
        }
        CHECK(xiaotai_identity_matches(after.device_id, after.device_key));
        CHECK(xiaotai_identity_generation() == gen + 1);
        if (!fail || fail == 2) {
            const unsigned commits = atomic_load(&commit_attempts);
            CHECK(!first_identity_recover());
            CHECK(atomic_load(&commit_attempts) == commits && xiaotai_identity_generation() == gen + 1);
        }
        char client[65];
        CHECK(!xiaotai_kv_get_str(SPACE, "client_id", client, sizeof client, WAIT_MS) && !client[0]);
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
        CHECK(xiaotai_identity_matches(after.device_id, after.device_key));
    }
    test_clear();
    const xiaotai_identity_config_t record = {.layout = XIAOTAI_IDENTITY_LAYOUT_RECORD, .space = SPACE};
    xiaotai_kv_host_fail_key("rebind_wal", FAULT);
    CHECK(test_load(&record) == XIAOTAI_IDENTITY_ABSENT);
    CHECK(!first_identity_install(before.device_id, before.device_key));
    const unsigned start = atomic_load(&commit_attempts);
    CHECK(!first_identity_replace(xiaotai_identity_generation(), after.device_id, after.device_key));
    CHECK(atomic_load(&commit_attempts) == start + 1);
    CHECK(test_load(&record) == XIAOTAI_IDENTITY_VALID);
    CHECK(xiaotai_identity_matches(after.device_id, after.device_key));
    xiaotai_kv_host_fail_key("identity", FAULT);
    CHECK(first_identity_replace(xiaotai_identity_generation(), before.device_id, before.device_key) == FAULT);
    xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
    completion_t reload = {0};
    CHECK(!xiaotai_signal_init(&reload.done));
    CHECK(!xiaotai_identity_reload(completed, &reload));
    CHECK(xiaotai_signal_take(&reload.done, WAIT_MS) && !reload.error);
    xiaotai_signal_deinit(&reload.done);
    CHECK(xiaotai_identity_matches(after.device_id, after.device_key));
}

static void check_reboot(void)
{
    /* Independent wire fixture, CRC-32/ISO-HDLC = 0x5c2637dc. */
    uint8_t wal[395] = {1, [391] = 0xdc, 0x37, 0x26, 0x5c};
    memcpy(wal + 4, after.device_id, 65);
    memcpy(wal + 69, after.device_key, 257);
    memcpy(wal + 326, after.client_id, 65);
    const xiaotai_identity_config_t config = {.storage_error_unbound = true};
    for (unsigned prefix = 0; prefix <= KEY_COUNT; ++prefix) {
        test_clear();
        test_set_str(SPACE, "device_id", before.device_id);
        test_set_str(SPACE, "secret", before.device_key);
        test_set_str(SPACE, "client_id", before.client_id);
        test_set_str(SPACE, "endpoint", "obsolete");
        CHECK(xiaotai_kv_set(SPACE, "identity_v1", wal, 392, WAIT_MS) == XIAOTAI_OK);
        CHECK(xiaotai_kv_set(SPACE, "rebind_wal", wal, sizeof wal, WAIT_MS) == XIAOTAI_OK);
        xiaotai_kv_op_t ops[XIAOTAI_IDENTITY_OPS_MAX];
        uint8_t record[XIAOTAI_IDENTITY_RECORD_BYTES];
        CHECK(xiaotai_identity_layout_save_ops(xiaotai_identity_settings(), &after, record, ops) == KEY_COUNT);
        if (prefix) CHECK(xiaotai_kv_commit(SPACE, ops, prefix, WAIT_MS) == XIAOTAI_OK);
        if (prefix < KEY_COUNT) {
            xiaotai_kv_host_fail_key(save_keys[prefix], FAULT);
            CHECK(test_load(&config) == XIAOTAI_IDENTITY_UNREADABLE);
            xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
        }
        CHECK(test_load(&config) == XIAOTAI_IDENTITY_VALID);
        CHECK(xiaotai_identity_matches(after.device_id, after.device_key));
        char client[65];
        CHECK(!xiaotai_kv_get_str(SPACE, "client_id", client, sizeof client, WAIT_MS));
        CHECK(!strcmp(client, after.client_id));
        uint8_t probe[395];
        size_t size = sizeof probe;
        CHECK(xiaotai_kv_get_blob_strict(SPACE, "rebind_wal", probe, &size, WAIT_MS) == XIAOTAI_ERR_NOT_FOUND);
        CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
        CHECK(xiaotai_identity_matches(after.device_id, after.device_key));
    }
    CHECK(!xiaotai_kv_set(SPACE, "rebind_wal", wal, sizeof wal - 1, WAIT_MS));
    CHECK(test_load(&config) == XIAOTAI_IDENTITY_UNREADABLE);
    wal[394] ^= 1;
    CHECK(!xiaotai_kv_set(SPACE, "rebind_wal", wal, sizeof wal, WAIT_MS));
    CHECK(test_load(&config) == XIAOTAI_IDENTITY_UNREADABLE);
    completion_t reset = {0};
    CHECK(!xiaotai_signal_init(&reset.done));
    submit(true, &reset);
    CHECK(!reset.error && test_load(NULL) == XIAOTAI_IDENTITY_ABSENT);
    test_set_str(SPACE, "rebind_wal", "wrong-type");
    CHECK(test_load(&config) == XIAOTAI_IDENTITY_UNREADABLE);
    xiaotai_kv_host_fail_key("rebind_wal", FAULT);
    CHECK(!xiaotai_identity_erase_for_restart(completed, &reset));
    CHECK(xiaotai_signal_take(&reset.done, WAIT_MS) && reset.error == FAULT);
    CHECK(!xiaotai_kv_flush(WAIT_MS));
    xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
    CHECK(!xiaotai_identity_erase_for_restart(completed, &reset));
    CHECK(xiaotai_signal_take(&reset.done, WAIT_MS) && !reset.error);
    CHECK(!xiaotai_kv_flush(WAIT_MS));
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_ABSENT);
    xiaotai_signal_deinit(&reset.done);
}

int main(int argc, char **argv)
{
    CHECK(argc == 1 || (argc == 2 && !strcmp(argv[1], "erase")));
    for (unsigned stage = 0; stage <= FAIL_COMMIT; ++stage) check_failure(argc == 2, stage);
    if (argc == 1) {
        check_admission();
        check_reboot();
        check_replacement();
    }
    test_clear();
    puts("identity: open, five key operations and commit propagate errors and permit retry");
    return 0;
}
