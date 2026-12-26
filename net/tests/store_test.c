// SPDX-License-Identifier: MIT
// Replaces legacy: tests/regression/test_wifi_credentials.py
// Replaces legacy: tests/xmini/test_wifi_credentials.c::wifi_credentials
// Replaces legacy storage cases: tests/regression/test_wifi_credentials.py,
// tests/xmini/test_platform_network.c, tests/xmini/test_wifi_credentials.c.
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "store.h"
#include "kv_backend.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"
#include "xiaotai_kv_host.h"
#include "xiaotai_net_host.h"

#define SPACE "wifi_test"
#define WAIT 2000U

/* External RAM, for the launcher case: the framework owner's stack is then PSRAM, as on a device. */
static atomic_bool external_ram;
bool __wrap_xiaotai_mem_has_external(void);
bool __wrap_xiaotai_mem_has_external(void) { return atomic_load(&external_ram); }

/* The network a launcher keeps (xiaotai_network_t.launcher_network): none by default. */
static struct {
    const char *ssid, *password;
    xiaotai_err_t result;
    atomic_uint calls;
} launcher = {.result = XIAOTAI_ERR_NOT_FOUND};

static xiaotai_err_t launcher_network(void *self, char *ssid, size_t ssid_capacity, char *password,
                                      size_t password_capacity)
{
    assert(!self && ssid_capacity == 33 && password_capacity == 65);
    /* It reads flash on a device: never from the framework owner, whose stack may be PSRAM. */
    assert(xiaotai_require_internal_stack("launcher network") == XIAOTAI_OK);
    atomic_fetch_add(&launcher.calls, 1);
    if (launcher.result != XIAOTAI_OK) return launcher.result;
    snprintf(ssid, ssid_capacity, "%s", launcher.ssid);
    snprintf(password, password_capacity, "%s", launcher.password);
    return XIAOTAI_OK;
}

static const xiaotai_network_t wifi = {.desc.kind = XIAOTAI_NETWORK_WIFI, .launcher_network = launcher_network};
static const xiaotai_module_t engine = {.name = "net", .init = xiaotai_engine_net_init,
    .start = xiaotai_engine_net_start};
static const xiaotai_module_t *const modules[] = {&engine};
static const xiaotai_framework_config_t framework = {.modules = modules, .module_count = 1};

enum { STORE_FAULT_NONE, STORE_FAULT_PAIR_WRITTEN, STORE_FAULT_MRU_WRITE, STORE_FAULT_COMMIT };
static atomic_int store_fault;

xiaotai_err_t __real_xiaotai_kv_backend_set(xiaotai_kv_handle_t handle, const char *key, bool text,
                                           const void *data, size_t size);
xiaotai_err_t __wrap_xiaotai_kv_backend_set(xiaotai_kv_handle_t handle, const char *key, bool text,
                                           const void *data, size_t size);
xiaotai_err_t __wrap_xiaotai_kv_backend_set(xiaotai_kv_handle_t handle, const char *key, bool text,
                                           const void *data, size_t size)
{
    if (atomic_load(&store_fault) == STORE_FAULT_MRU_WRITE && !strcmp(key, "known")) {
        atomic_store(&store_fault, STORE_FAULT_NONE);
        return XIAOTAI_ERR_TIMEOUT;
    }
    const xiaotai_err_t result = __real_xiaotai_kv_backend_set(handle, key, text, data, size);
    if (atomic_load(&store_fault) == STORE_FAULT_PAIR_WRITTEN && !strcmp(key, "credentials")) {
        assert(result == XIAOTAI_OK && !text && size == 99);
        atomic_store(&store_fault, STORE_FAULT_NONE);
        return XIAOTAI_FAIL;
    }
    return result;
}

xiaotai_err_t __real_xiaotai_kv_backend_commit(xiaotai_kv_handle_t handle);
xiaotai_err_t __wrap_xiaotai_kv_backend_commit(xiaotai_kv_handle_t handle);
xiaotai_err_t __wrap_xiaotai_kv_backend_commit(xiaotai_kv_handle_t handle)
{
    if (atomic_load(&store_fault) == STORE_FAULT_COMMIT) {
        atomic_store(&store_fault, STORE_FAULT_NONE);
        return XIAOTAI_ERR_TIMEOUT;
    }
    return __real_xiaotai_kv_backend_commit(handle);
}

const xiaotai_network_t *xiaotai_hal_network(size_t i) { return i == 0 ? &wifi : NULL; }

static xiaotai_net_credentials_t fixture(char letter, size_t password_size)
{
    xiaotai_net_credentials_t c = {0};
    c.ssid[0] = letter;
    memset(c.password, letter, password_size);
    return c;
}

static xiaotai_signal_t owner_sync_signal;

static void give_owner_sync(void *ctx) { xiaotai_signal_give(ctx); }

static void owner_sync(void)
{
    assert(xiaotai_run(give_owner_sync, &owner_sync_signal) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&owner_sync_signal, WAIT));
}

static void settle(void)
{
    /* Drain the framework owner first so XIAOTAI_EVENT_STARTED (and any other
     * owner-dispatched work) reaches the net worker before syncing it. */
    owner_sync();
    assert(xiaotai_net_host_sync(WAIT) == XIAOTAI_OK);
    assert(xiaotai_net_host_sync(WAIT) == XIAOTAI_OK);
    owner_sync();
    assert(xiaotai_kv_flush(WAIT) == XIAOTAI_OK);
}

static void start(xiaotai_net_store_layout_t layout, unsigned capacity, bool short_password)
{
    const xiaotai_net_config_t cfg = {.space = SPACE, .layout = layout,
        .history_capacity = capacity, .serial_short_passwords = short_password};
    assert(xiaotai_net_configure(&cfg) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&framework) == XIAOTAI_OK);
    settle();
}

static void stop(void)
{
    settle();
    xiaotai_net_reset();
    xiaotai_framework_reset();
    xiaotai_net_host_reset();
    xiaotai_kv_host_clear();
}

/* As stop(), keeping what is stored. */
static void stop_keep(void)
{
    settle();
    xiaotai_net_reset();
    xiaotai_framework_reset();
    xiaotai_net_host_reset();
}

static xiaotai_err_t load(net_call_t *call)
{
    xiaotai_net_credentials_t c;
    const xiaotai_err_t result = net_store_load(&c);
    memcpy(call->data, &c, sizeof(c));
    call->size = sizeof(c);
    return result;
}

static void read_credentials(xiaotai_err_t expected, const xiaotai_net_credentials_t *expected_value)
{
    xiaotai_net_credentials_t c;
    memset(&c, 0xab, sizeof(c));
    size_t size;
    assert(net_call(load, 0, NULL, 0, &c, sizeof(c), &size, WAIT) == expected);
    assert(size == sizeof(c));
    const xiaotai_net_credentials_t empty = {0};
    assert(!memcmp(&c, expected_value ? expected_value : &empty, size));
}

static xiaotai_err_t flag(net_call_t *call)
{
    bool marked;
    const xiaotai_err_t result = net_store_boot_flag(&marked);
    assert(result != XIAOTAI_OK || marked == (call->arg != 0));
    call->size = 0;
    return result;
}

static xiaotai_err_t boot_request(net_call_t *call)
{
    call->size = 0;
    return net_store_request_boot(call->arg != 0);
}

static xiaotai_err_t clear_flag(net_call_t *call)
{
    call->size = 0;
    return net_store_clear_boot();
}

static void command(xiaotai_err_t (*fn)(net_call_t *), unsigned arg, xiaotai_err_t want)
{
    assert(net_call(fn, arg, NULL, 0, NULL, 0, NULL, WAIT) == want);
}

static uint32_t token_for(const char *ssid, unsigned wanted_joins)
{
    xiaotai_net_host_record_t records[XIAOTAI_NET_HOST_RECORDS_MAX];
    const size_t n = xiaotai_net_host_records(records, XIAOTAI_NET_HOST_RECORDS_MAX);
    unsigned joins = 0;
    uint32_t token = 0;
    for (size_t i = 0; i < n; ++i) {
        if (records[i].call != XIAOTAI_NET_HOST_JOIN) continue;
        ++joins;
        if (records[i].has_credentials && !strcmp(records[i].credentials.ssid, ssid)) token = records[i].token;
    }
    assert(joins == wanted_joins);
    return token;
}

static void flags_and_record(void)
{
    const xiaotai_net_credentials_t a = fixture('a', 8), b = fixture('b', 64);
    assert(!xiaotai_net_has_saved_credentials());
    assert(xiaotai_net_set_credentials(&a) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_kv_set_str(SPACE, "ssid", a.ssid, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str(SPACE, "password", a.password, WAIT) == XIAOTAI_OK);
    start(XIAOTAI_NET_STORE_RECORD, 4, false);
    assert(xiaotai_net_has_saved_credentials());
    const uint32_t old = token_for(a.ssid, 1);
    assert(old);
    read_credentials(XIAOTAI_OK, &a);
    command(flag, 0, XIAOTAI_OK);
    command(boot_request, 0, XIAOTAI_OK);
    assert(xiaotai_net_has_saved_credentials());
    command(flag, 1, XIAOTAI_OK);
    read_credentials(XIAOTAI_OK, &a);
    assert(xiaotai_net_set_credentials(&b) == XIAOTAI_OK && token_for(a.ssid, 1) == old);
    command(flag, 0, XIAOTAI_OK);
    uint8_t wire[99] = {1};
    memcpy(wire + 1, &b, sizeof(b));
    uint8_t bytes[99];
    size_t n = sizeof(bytes);
    assert(xiaotai_kv_get(SPACE, "credentials", bytes, &n, WAIT) == XIAOTAI_OK && n == sizeof(wire));
    assert(!memcmp(wire, bytes, n));
    char legacy[33];
    assert(xiaotai_kv_get_str(SPACE, "ssid", legacy, sizeof(legacy), WAIT) == XIAOTAI_OK);
    assert(!strcmp(legacy, a.ssid));

    const xiaotai_net_driver_event_t address = {.kind = XIAOTAI_NET_DRIVER_ADDRESS, .token = old, .ipv4 = 1};
    assert(xiaotai_net_host_emit(&address) == XIAOTAI_OK);
    settle();
    uint8_t known[492];
    n = sizeof(known);
    assert(xiaotai_kv_get(SPACE, "known", known, &n, WAIT) == XIAOTAI_OK && n == 394);
    assert(known[1] == 1 && !memcmp(known + 2, &a, sizeof(a)));

    wire[0] = 2;
    assert(xiaotai_kv_set(SPACE, "credentials", wire, sizeof(wire), WAIT) == XIAOTAI_OK);
    read_credentials(XIAOTAI_FAIL, NULL);
    wire[0] = 1;
    assert(xiaotai_kv_set(SPACE, "credentials", wire, sizeof(wire) - 1, WAIT) == XIAOTAI_OK);
    read_credentials(XIAOTAI_ERR_INVALID_SIZE, NULL);
    memset(wire + 1, 'x', 33);
    assert(xiaotai_kv_set(SPACE, "credentials", wire, sizeof(wire), WAIT) == XIAOTAI_OK);
    read_credentials(XIAOTAI_FAIL, NULL);
    assert(xiaotai_kv_set_u8(SPACE, "credentials", 1, WAIT) == XIAOTAI_OK);
    read_credentials(XIAOTAI_ERR_INVALID_ARG, NULL); /* A present wrong type never revives legacy. */
    assert(xiaotai_kv_erase(SPACE, "credentials", WAIT) == XIAOTAI_OK);
    read_credentials(XIAOTAI_OK, &a);

    uint32_t ticket;
    assert(xiaotai_net_maintenance_begin(&ticket) == XIAOTAI_OK && ticket);
    assert(xiaotai_net_set_credentials(&b) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_net_forget_credentials() == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_net_maintenance_end(ticket);
    xiaotai_kv_host_fail_key("provision", XIAOTAI_FAIL);
    assert(xiaotai_net_set_credentials(&b) == XIAOTAI_FAIL);
    read_credentials(XIAOTAI_OK, &b); /* KV batches do not promise rollback after failure. */
    assert(!xiaotai_net_has_saved_credentials()); /* A partial commit is not confirmation. */
    xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
    assert(xiaotai_net_set_credentials(&b) == XIAOTAI_OK && xiaotai_net_has_saved_credentials());
    command(boot_request, 1, XIAOTAI_OK);
    command(flag, 1, XIAOTAI_OK);
    read_credentials(XIAOTAI_ERR_NOT_FOUND, NULL);
    assert(!xiaotai_net_has_saved_credentials());
    command(clear_flag, 0, XIAOTAI_OK);
    command(flag, 0, XIAOTAI_OK);
    assert(xiaotai_net_forget_credentials() == XIAOTAI_OK);
    n = sizeof(known);
    assert(xiaotai_kv_get(SPACE, "known", known, &n, WAIT) == XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_net_generation()); /* Clear only storage; this does not disconnect. */
    stop();
}

static void record_failures(void)
{
    static const xiaotai_net_credentials_t old_pair = {.ssid = "old-ap", .password = "old-password"};
    static const xiaotai_net_credentials_t next = {.ssid = "new-ap", .password = "new-password"};
    static const xiaotai_net_credentials_t written = {.ssid = "next-ap", .password = "next-password"};
    static const xiaotai_net_credentials_t unconfirmed = {.ssid = "last-ap", .password = "last-password"};
    assert(xiaotai_kv_set_str(SPACE, "ssid", old_pair.ssid, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str(SPACE, "password", old_pair.password, WAIT) == XIAOTAI_OK);
    start(XIAOTAI_NET_STORE_RECORD, 5, false);
    read_credentials(XIAOTAI_OK, &old_pair);
    xiaotai_kv_host_fail(XIAOTAI_ERR_TIMEOUT);
    read_credentials(XIAOTAI_ERR_TIMEOUT, NULL);
    assert(xiaotai_net_set_credentials(&next) == XIAOTAI_ERR_TIMEOUT);
    xiaotai_kv_host_fail(XIAOTAI_OK);

    xiaotai_kv_host_counts_t before, after;
    xiaotai_kv_host_counts(&before);
    xiaotai_kv_host_fail_key("credentials", XIAOTAI_FAIL);
    assert(xiaotai_net_set_credentials(&next) == XIAOTAI_FAIL);
    xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
    xiaotai_kv_host_counts(&after);
    assert(before.commits == after.commits);
    read_credentials(XIAOTAI_OK, &old_pair);
    assert(xiaotai_net_set_credentials(&next) == XIAOTAI_OK);
    read_credentials(XIAOTAI_OK, &next);

    atomic_store(&store_fault, STORE_FAULT_PAIR_WRITTEN);
    assert(xiaotai_net_set_credentials(&written) == XIAOTAI_FAIL);
    assert(atomic_load(&store_fault) == STORE_FAULT_NONE && !xiaotai_net_has_saved_credentials());
    read_credentials(XIAOTAI_OK, &written);
    atomic_store(&store_fault, STORE_FAULT_COMMIT);
    assert(xiaotai_net_set_credentials(&unconfirmed) == XIAOTAI_ERR_TIMEOUT);
    assert(atomic_load(&store_fault) == STORE_FAULT_NONE && !xiaotai_net_has_saved_credentials());
    read_credentials(XIAOTAI_OK, &unconfirmed);
    assert(xiaotai_net_set_credentials(&unconfirmed) == XIAOTAI_OK);
    char retained[65];
    assert(xiaotai_kv_get_str(SPACE, "password", retained, sizeof(retained), WAIT) == XIAOTAI_OK);
    assert(!strcmp(retained, old_pair.password));
    uint8_t wire[99], wanted[99] = {1};
    memcpy(wanted + 1, &unconfirmed, sizeof(unconfirmed));
    size_t size = sizeof(wire);
    assert(xiaotai_kv_get(SPACE, "credentials", wire, &size, WAIT) == XIAOTAI_OK);
    assert(size == sizeof(wanted) && !memcmp(wire, wanted, size));
    puts("legacy credential storage: open/write/commit faults, atomic pair, old strings kept, exact 99-byte recovery");
    stop();
}

static xiaotai_err_t admission(net_call_t *call)
{
    const xiaotai_net_credentials_t c = fixture('v', 7);
    assert(!net_credentials_valid_for(&c, XIAOTAI_PROVISION_PORTAL));
    assert(net_credentials_valid_for(&c, XIAOTAI_PROVISION_SERIAL) == (call->arg != 0));
    call->size = 0;
    return XIAOTAI_OK;
}

static void plain(void)
{
    const xiaotai_net_credentials_t short_key = fixture('e', 7);
    assert(xiaotai_kv_set(SPACE, "wifi", &short_key, sizeof(short_key), WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set_u8(SPACE, "other", 42, WAIT) == XIAOTAI_OK);
    start(XIAOTAI_NET_STORE_PLAIN, 0, false);
    assert(xiaotai_net_has_saved_credentials());
    assert(token_for(short_key.ssid, 1));
    read_credentials(XIAOTAI_OK, &short_key);
    assert(xiaotai_net_set_credentials(&short_key) == XIAOTAI_ERR_INVALID_ARG);
    command(admission, 0, XIAOTAI_OK);
    command(boot_request, 0, XIAOTAI_OK);
    command(flag, 1, XIAOTAI_OK);
    read_credentials(XIAOTAI_OK, &short_key);
    assert(xiaotai_net_forget_credentials() == XIAOTAI_OK);
    assert(!xiaotai_net_has_saved_credentials());
    command(flag, 1, XIAOTAI_OK);
    read_credentials(XIAOTAI_ERR_NOT_FOUND, NULL);
    uint8_t other;
    assert(xiaotai_kv_get_u8(SPACE, "other", &other, WAIT) == XIAOTAI_OK && other == 42);
    stop();
}

static void serial(void)
{
    start(XIAOTAI_NET_STORE_PLAIN, 0, true);
    assert(!xiaotai_net_has_saved_credentials());
    command(admission, 1, XIAOTAI_OK);
    for (size_t i = 1; i <= 7; ++i) {
        const xiaotai_net_credentials_t c = fixture('p', i);
        command(boot_request, 1, XIAOTAI_OK);
        command(flag, 1, XIAOTAI_OK);
        read_credentials(XIAOTAI_ERR_NOT_FOUND, NULL);
        assert(xiaotai_net_set_credentials(&c) == XIAOTAI_OK);
        assert(xiaotai_net_has_saved_credentials());
        xiaotai_net_credentials_t wire;
        size_t size = sizeof(wire);
        assert(xiaotai_kv_get(SPACE, "wifi", &wire, &size, WAIT) == XIAOTAI_OK && size == 98);
        assert(!memcmp(&c, &wire, size));
        command(flag, 0, XIAOTAI_OK);
    }
    assert(!token_for("p", 0));
    stop();
    assert(!xiaotai_net_has_saved_credentials());
}

static void *store_while_flash_busy(void *unused)
{
    (void)unused;
    const xiaotai_net_credentials_t c = fixture('t', 8);
    assert(xiaotai_net_set_credentials(&c) == XIAOTAI_ERR_TIMEOUT);
    return NULL;
}

static void timeout(void)
{
    start(XIAOTAI_NET_STORE_PLAIN, 0, false);
    xiaotai_kv_host_gate(false);
    pthread_t request;
    assert(!pthread_create(&request, NULL, store_while_flash_busy, NULL));
    assert(xiaotai_kv_host_wait_held(WAIT));
    uint32_t ticket;
    assert(xiaotai_net_maintenance_begin(&ticket) == XIAOTAI_ERR_INVALID_STATE);
    assert(!pthread_join(request, NULL));
    /* The caller and the KV wait use equal budgets with different start
     * times. Keep flash held until the worker's own timeout is observed. */
    assert(xiaotai_net_host_sync(WAIT) == XIAOTAI_OK);
    xiaotai_kv_host_gate(true);
    settle();
    const xiaotai_net_credentials_t c = fixture('t', 8);
    read_credentials(XIAOTAI_OK, &c);
    assert(!xiaotai_net_has_saved_credentials()); /* The timed-out writer did not confirm. */
    stop();
}

static void lengths(void)
{
    assert(!xiaotai_net_credentials_valid(NULL));
    for (size_t ssid = 0; ssid <= 33; ++ssid) {
        for (size_t password = 0; password <= 65; ++password) {
            xiaotai_net_credentials_t c = {0};
            memset(c.ssid, 'u', ssid);
            memset(c.password, 'v', password);
            assert(xiaotai_net_credentials_valid(&c) ==
                   (ssid >= 1 && ssid <= 32 && (password == 0 || (password >= 8 && password <= 64))));
        }
    }
}

static xiaotai_err_t history_remember(net_call_t *call)
{
    xiaotai_net_credentials_t c;
    memcpy(&c, call->data, sizeof(c));
    net_history_remember(&c);
    call->size = 0;
    return XIAOTAI_OK;
}

static void remember(xiaotai_net_credentials_t c)
{
    assert(net_call(history_remember, 0, &c, sizeof(c), NULL, 0, NULL, WAIT) == XIAOTAI_OK);
    settle();
}

static xiaotai_err_t history_security(net_call_t *call)
{
    (void)call;
    char password[65];
    assert(net_history_saved("m", true) && !net_history_saved("m", false));
    assert(net_history_password("m", false, password) == XIAOTAI_ERR_NOT_FOUND && !password[0]);
    assert(net_history_password("m", true, password) == XIAOTAI_OK && password[0] == 'm');
    xiaotai_net_network_t names[5];
    size_t count = 0;
    assert(net_history_list(names, 5, &count) == XIAOTAI_OK && count);
    assert(!strcmp(names[0].ssid, "m") && names[0].saved && !names[0].available && names[0].secure);
    return XIAOTAI_OK;
}

static void history_record(unsigned capacity)
{
    const size_t wire_size = 2 + capacity * 98;
    uint8_t wire[492] = {1, 0}, actual[492];
    assert(xiaotai_kv_set(SPACE, "known", wire, wire_size, WAIT) == XIAOTAI_OK);
    start(XIAOTAI_NET_STORE_RECORD, capacity == 4 ? 5 : 4, false);
    for (char c = 'a'; c <= 'f'; ++c) remember(fixture(c, 8));
    size_t size = sizeof(actual);
    assert(xiaotai_kv_get(SPACE, "known", actual, &size, WAIT) == XIAOTAI_OK && size == wire_size);
    assert(actual[0] == 1 && actual[1] == capacity);
    for (unsigned i = 0; i < capacity; ++i) assert(actual[2 + i * 98] == 'f' - (char)i);
    remember(fixture('d', 9));
    size = sizeof(actual);
    assert(xiaotai_kv_get(SPACE, "known", actual, &size, WAIT) == XIAOTAI_OK && size == wire_size);
    assert(actual[2] == 'd' && actual[100] == 'f' && actual[2 + 33 + 8] == 'd');
    xiaotai_kv_host_counts_t before, after;
    xiaotai_kv_host_counts(&before);
    remember(fixture('d', 9));
    xiaotai_kv_host_counts(&after);
    assert(after.writes == before.writes);

    assert(net_gate_coprocessor_begin() == XIAOTAI_OK);
    remember(fixture('n', 8));
    size = sizeof(actual);
    assert(xiaotai_kv_get(SPACE, "known", actual, &size, WAIT) == XIAOTAI_OK && actual[2] == 'd');
    net_gate_coprocessor_end();
    settle();
    size = sizeof(actual);
    assert(xiaotai_kv_get(SPACE, "known", actual, &size, WAIT) == XIAOTAI_OK && actual[2] == 'n');

    uint32_t ticket;
    assert(xiaotai_net_maintenance_begin(&ticket) == XIAOTAI_OK);
    remember(fixture('m', 8));
    size = sizeof(actual);
    assert(xiaotai_kv_get(SPACE, "known", actual, &size, WAIT) == XIAOTAI_OK && actual[2] == 'n');
    xiaotai_net_maintenance_end(ticket);
    settle();
    command(history_security, 0, XIAOTAI_OK);
    assert(xiaotai_net_forget_credentials() == XIAOTAI_OK);
    remember(fixture('m', 8));
    size = sizeof(actual);
    assert(xiaotai_kv_get(SPACE, "known", actual, &size, WAIT) == XIAOTAI_ERR_NOT_FOUND);
    stop();
}

static xiaotai_err_t list_history(net_call_t *call)
{
    xiaotai_net_network_t list[5];
    size_t count = 0;
    const xiaotai_err_t result = net_history_list(list, 5, &count);
    assert(result == XIAOTAI_OK || count == 0);
    call->size = 0;
    return result;
}

static void history_write_failures(void)
{
    start(XIAOTAI_NET_STORE_RECORD, 5, false);
    const xiaotai_net_credentials_t home = {.ssid = "home", .password = "fixture-only"};
    remember(home);
    uint8_t first[492], wire[492];
    size_t size = sizeof(first);
    assert(xiaotai_kv_get(SPACE, "known", first, &size, WAIT) == XIAOTAI_OK && size == sizeof(first));
    assert(first[0] == 1 && first[1] == 1 && !memcmp(first + 2, &home, sizeof(home)));
    xiaotai_kv_host_counts_t original, repeated;
    xiaotai_kv_host_counts(&original);
    for (unsigned i = 0; i < 100; ++i) remember(home);
    xiaotai_kv_host_counts(&repeated);
    assert(original.writes == repeated.writes);

    const xiaotai_net_credentials_t retry = {.ssid = "write-fails", .password = "updated-fixture"};
    atomic_store(&store_fault, STORE_FAULT_MRU_WRITE);
    remember(retry);
    assert(atomic_load(&store_fault) == STORE_FAULT_NONE);
    size = sizeof(wire);
    assert(xiaotai_kv_get(SPACE, "known", wire, &size, WAIT) == XIAOTAI_OK && size == sizeof(first));
    assert(!memcmp(wire, first, size));
    xiaotai_kv_host_fail_key("known", XIAOTAI_ERR_TIMEOUT);
    command(list_history, 0, XIAOTAI_ERR_TIMEOUT);
    xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
    remember(retry);
    size = sizeof(wire);
    assert(xiaotai_kv_get(SPACE, "known", wire, &size, WAIT) == XIAOTAI_OK && size == sizeof(wire));
    assert(wire[0] == 1 && wire[1] == 2 && !memcmp(wire + 2, &retry, sizeof(retry)));
    assert(!memcmp(wire + 2 + sizeof(retry), &home, sizeof(home)));
    command(list_history, 0, XIAOTAI_OK);
    puts("legacy MRU: 100 repeats no writes, failed 492-byte write preserves history, read failure and retry recover");
    stop();
}

static void incompatible_history(unsigned variant)
{
    uint8_t wire[493] = {1, 0}, actual[493];
    size_t size = 394;
    if (variant == 0) wire[0] = 2;
    else if (variant == 1) wire[1] = 5;
    else if (variant == 2) { wire[1] = 1; memset(wire + 2, 'x', 33); }
    else if (variant == 3) size = 393;
    else if (variant == 4) size = 493;
    else if (variant == 5) {
        const xiaotai_net_credentials_t same = fixture('s', 8);
        wire[1] = 2;
        memcpy(wire + 2, &same, sizeof(same));
        memcpy(wire + 100, &same, sizeof(same));
    }
    if (variant == 6) assert(xiaotai_kv_set_u8(SPACE, "known", 9, WAIT) == XIAOTAI_OK);
    else assert(xiaotai_kv_set(SPACE, "known", wire, size, WAIT) == XIAOTAI_OK);
    start(XIAOTAI_NET_STORE_RECORD, 4, false);
    remember(fixture('m', 8));
    xiaotai_net_status_t link;
    xiaotai_net_status(&link);
    assert(link.state == XIAOTAI_NET_UNCONFIGURED);
    const xiaotai_net_scan_status_t scan = *net_scan_edit();
    net_snapshot_cancel();
    assert(scan.history_error);
    if (variant == 6) {
        uint8_t value;
        assert(xiaotai_kv_get_u8(SPACE, "known", &value, WAIT) == XIAOTAI_OK && value == 9);
    } else {
        size_t actual_size = sizeof(actual);
        assert(xiaotai_kv_get(SPACE, "known", actual, &actual_size, WAIT) == XIAOTAI_OK);
        assert(actual_size == size && !memcmp(actual, wire, size));
    }
    assert(xiaotai_kv_erase(SPACE, "known", WAIT) == XIAOTAI_OK);
    remember(fixture('m', 8));
    size = sizeof(actual);
    assert(xiaotai_kv_get(SPACE, "known", actual, &size, WAIT) == XIAOTAI_ERR_NOT_FOUND);
    stop();
}

static void launcher_as(const char *ssid, const char *password, xiaotai_err_t result)
{
    launcher.ssid = ssid;
    launcher.password = password;
    launcher.result = result;
    atomic_store(&launcher.calls, 0);
}

/* Nothing joined, nothing reported saved, and the launcher was asked once. */
static void launcher_unused(xiaotai_live_boot_network_t expected)
{
    start(XIAOTAI_NET_STORE_RECORD, 4, false);
    assert(xiaotai_net_live_boot_network() == expected);
    assert(!xiaotai_net_has_saved_credentials() && atomic_load(&launcher.calls) == 1);
    assert(!token_for("", 0));
    stop();
}

static struct {
    xiaotai_signal_t started_entered;
    xiaotai_signal_t started_release;
    xiaotai_signal_t settle_entered;
    xiaotai_signal_t settle_done;
    unsigned observed_calls;
    bool observed_saved;
} started_gate;

static void on_started_gate(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    xiaotai_signal_give(&started_gate.started_entered);
    assert(xiaotai_signal_take(&started_gate.started_release, WAIT));
}

static xiaotai_err_t started_gate_init(void)
{
    return XIAOTAI_EVENT_SUBSCRIBE_CONST(XIAOTAI_EVENT_STARTED, on_started_gate, NULL);
}

static void *settle_for_started_gate(void *unused)
{
    (void)unused;
    xiaotai_signal_give(&started_gate.settle_entered);
    settle();
    started_gate.observed_calls = atomic_load(&launcher.calls);
    started_gate.observed_saved = xiaotai_net_has_saved_credentials();
    xiaotai_signal_give(&started_gate.settle_done);
    return NULL;
}

/* Regression: settle() must wait for the framework owner to dispatch
 * XIAOTAI_EVENT_STARTED to net before syncing the net worker. */
static void launcher_waits_for_started_event(const xiaotai_net_credentials_t *vibe)
{
    static const xiaotai_module_t gate_module = {.name = "started_gate", .init = started_gate_init};
    static const xiaotai_module_t *const gated_modules[] = {&gate_module, &engine};
    static const xiaotai_framework_config_t gated_framework = {.modules = gated_modules, .module_count = 2};

    assert(xiaotai_signal_init(&started_gate.started_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&started_gate.started_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&started_gate.settle_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&started_gate.settle_done) == XIAOTAI_OK);
    started_gate.observed_calls = 0;
    started_gate.observed_saved = false;

    launcher_as(vibe->ssid, vibe->password, XIAOTAI_OK);
    const xiaotai_net_config_t cfg = {.space = SPACE, .layout = XIAOTAI_NET_STORE_RECORD, .history_capacity = 4};
    assert(xiaotai_net_configure(&cfg) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&gated_framework) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&started_gate.started_entered, WAIT));

    pthread_t settler;
    assert(!pthread_create(&settler, NULL, settle_for_started_gate, NULL));
    assert(xiaotai_signal_take(&started_gate.settle_entered, WAIT));
    /* The net worker is already idle, but XIAOTAI_EVENT_STARTED has not reached it yet. */
    assert(xiaotai_net_host_sync(WAIT) == XIAOTAI_OK);
    assert(!xiaotai_signal_take(&started_gate.settle_done, 20));
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_PENDING);

    xiaotai_signal_give(&started_gate.started_release);
    assert(xiaotai_signal_take(&started_gate.settle_done, WAIT));
    assert(!pthread_join(settler, NULL));
    assert(started_gate.observed_saved && started_gate.observed_calls == 1);
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_LAUNCHER);
    assert(token_for(vibe->ssid, 1));

    stop();
    xiaotai_signal_deinit(&started_gate.started_entered);
    xiaotai_signal_deinit(&started_gate.started_release);
    xiaotai_signal_deinit(&started_gate.settle_entered);
    xiaotai_signal_deinit(&started_gate.settle_done);
}

static void launcher_fallback(void)
{
    static const xiaotai_net_credentials_t vibe = {.ssid = "vibe-ap", .password = "vibe-password"};
    atomic_store(&external_ram, true);
    launcher_waits_for_started_event(&vibe);
    /* Nothing stored: the launcher's network is joined, and never saved as ours. */
    launcher_as(vibe.ssid, vibe.password, XIAOTAI_OK);
    start(XIAOTAI_NET_STORE_RECORD, 4, false);
    assert(xiaotai_net_has_saved_credentials() && atomic_load(&launcher.calls) == 1);
    assert(token_for(vibe.ssid, 1));
    read_credentials(XIAOTAI_ERR_NOT_FOUND, NULL);
    char ssid[33];
    assert(xiaotai_kv_get_str(SPACE, "ssid", ssid, sizeof(ssid), WAIT) == XIAOTAI_ERR_NOT_FOUND);
    /* A network provisioned here is saved and used from then on. */
    const xiaotai_net_credentials_t own = fixture('o', 12);
    assert(xiaotai_net_set_credentials(&own) == XIAOTAI_OK);
    read_credentials(XIAOTAI_OK, &own);
    stop();

    /* Our own stored network wins; the launcher is not even asked. */
    const xiaotai_net_credentials_t a = fixture('a', 8);
    assert(xiaotai_kv_set_str(SPACE, "ssid", a.ssid, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str(SPACE, "password", a.password, WAIT) == XIAOTAI_OK);
    launcher_as(vibe.ssid, vibe.password, XIAOTAI_OK);
    start(XIAOTAI_NET_STORE_RECORD, 4, false);
    assert(xiaotai_net_has_saved_credentials() && atomic_load(&launcher.calls) == 0);
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_SAVED);
    assert(token_for(a.ssid, 1));
    stop();

    /* None kept, a read error, a password too short to join: provisioning as before. */
    launcher_as(NULL, NULL, XIAOTAI_ERR_NOT_FOUND);
    launcher_unused(XIAOTAI_LIVE_BOOT_NET_NONE);
    launcher_as(vibe.ssid, vibe.password, XIAOTAI_FAIL);
    launcher_unused(XIAOTAI_LIVE_BOOT_NET_ERROR);
    launcher_as(vibe.ssid, "short", XIAOTAI_OK);
    launcher_unused(XIAOTAI_LIVE_BOOT_NET_ERROR);

    /* A requested provisioning boot does not fall back to it. */
    assert(xiaotai_kv_set_u8(SPACE, "provision", 1, WAIT) == XIAOTAI_OK);
    launcher_as(vibe.ssid, vibe.password, XIAOTAI_OK);
    start(XIAOTAI_NET_STORE_RECORD, 4, false);
    assert(!xiaotai_net_has_saved_credentials() && atomic_load(&launcher.calls) == 0);
    stop();
    launcher_as(NULL, NULL, XIAOTAI_ERR_NOT_FOUND);
    atomic_store(&external_ram, false);
    puts("launcher network: used only while nothing is stored, never saved, provisioning boot and bad values skip it");
}

/* The driver was given exactly this pair, in one join. */
static bool joined_with(const char *ssid, const char *password)
{
    xiaotai_net_host_record_t records[XIAOTAI_NET_HOST_RECORDS_MAX];
    const size_t n = xiaotai_net_host_records(records, XIAOTAI_NET_HOST_RECORDS_MAX);
    if (!token_for(ssid, 1)) return false;
    for (size_t i = 0; i < n; ++i) {
        if (records[i].call == XIAOTAI_NET_HOST_JOIN) return !strcmp(records[i].credentials.password, password);
    }
    return false;
}

#define IMPORT "legacy_cfg"

static void start_import(const char *own, const char *import)
{
    const xiaotai_net_config_t cfg = {.space = own, .import_space = import, .history_capacity = 4};
    assert(xiaotai_net_configure(&cfg) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&framework) == XIAOTAI_OK);
    settle();
}

/* The import namespace holds exactly the bytes it was given. */
static void import_unchanged(const uint8_t *record, size_t record_size, const char *ssid, const char *password)
{
    uint8_t blob[128];
    size_t size = sizeof(blob);
    if (record) {
        assert(xiaotai_kv_get(IMPORT, "credentials", blob, &size, WAIT) == XIAOTAI_OK);
        assert(size == record_size && !memcmp(blob, record, size));
    } else {
        assert(xiaotai_kv_get(IMPORT, "credentials", blob, &size, WAIT) == XIAOTAI_ERR_NOT_FOUND);
    }
    char text[65];
    if (ssid) {
        assert(xiaotai_kv_get_str(IMPORT, "ssid", text, sizeof(text), WAIT) == XIAOTAI_OK && !strcmp(text, ssid));
        assert(xiaotai_kv_get_str(IMPORT, "password", text, sizeof(text), WAIT) == XIAOTAI_OK &&
               !strcmp(text, password));
    }
    size = sizeof(blob);
    assert(xiaotai_kv_get(IMPORT, "known", blob, &size, WAIT) == XIAOTAI_ERR_NOT_FOUND);
    size = sizeof(blob);
    assert(xiaotai_kv_get(IMPORT, "provision", blob, &size, WAIT) == XIAOTAI_ERR_NOT_FOUND);
}

static void import_read_only(void)
{
    /* Only another namespace, of the right length, can be imported. */
    xiaotai_net_config_t bad = {.space = SPACE, .import_space = SPACE};
    assert(xiaotai_net_configure(&bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_net_config_t){.import_space = "wifi_cfg"};
    assert(xiaotai_net_configure(&bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_net_config_t){.space = SPACE, .import_space = "a-namespace-too-long"};
    assert(xiaotai_net_configure(&bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_net_config_t){.space = SPACE, .import_space = ""};
    assert(xiaotai_net_configure(&bad) == XIAOTAI_ERR_INVALID_ARG);

    /* The earlier firmware's record: joined, never copied as ours, never touched. */
    const xiaotai_net_credentials_t old = fixture('l', 10);
    uint8_t record[99] = {1};
    memcpy(record + 1, &old, sizeof(old));
    assert(xiaotai_kv_set(IMPORT, "credentials", record, sizeof(record), WAIT) == XIAOTAI_OK);
    launcher_as(NULL, NULL, XIAOTAI_ERR_NOT_FOUND);
    const xiaotai_net_config_t diagnostic = {
        .space = SPACE, .import_space = IMPORT, .skip_history_update = true};
    assert(xiaotai_net_configure(&diagnostic) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&framework) == XIAOTAI_OK);
    settle();
    const xiaotai_net_driver_event_t joined = {
        .kind = XIAOTAI_NET_DRIVER_ADDRESS, .token = token_for(old.ssid, 1), .ipv4 = 1};
    assert(joined.token && xiaotai_net_host_emit(&joined) == XIAOTAI_OK);
    settle();
    stop_keep();
    uint8_t history[492];
    size_t bytes = sizeof(history);
    assert(xiaotai_kv_get(SPACE, "known", history, &bytes, WAIT) == XIAOTAI_ERR_NOT_FOUND);
    import_unchanged(record, sizeof(record), NULL, NULL);
    launcher_as(NULL, NULL, XIAOTAI_ERR_NOT_FOUND);
    start_import(SPACE, IMPORT);
    assert(xiaotai_net_has_saved_credentials() && atomic_load(&launcher.calls) == 1);
    assert(token_for(old.ssid, 1));
    read_credentials(XIAOTAI_ERR_NOT_FOUND, NULL);
    /* Forgetting erases this engine's namespace only. */
    assert(xiaotai_net_forget_credentials() == XIAOTAI_OK);
    settle();
    assert(!xiaotai_net_has_saved_credentials());
    stop_keep();
    import_unchanged(record, sizeof(record), NULL, NULL);

    /* A network provisioned here is ours from then on; the import is not read again. */
    start_import(SPACE, IMPORT);
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_NONE);
    const xiaotai_net_credentials_t own = fixture('o', 12);
    assert(xiaotai_net_set_credentials(&own) == XIAOTAI_OK);
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_NONE);
    read_credentials(XIAOTAI_OK, &own);
    stop_keep();
    start_import(SPACE, IMPORT);
    assert(token_for(own.ssid, 1));
    stop_keep();
    import_unchanged(record, sizeof(record), NULL, NULL);
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);

    /* The launcher, when it has a network, comes first. */
    static const xiaotai_net_credentials_t vibe = {.ssid = "vibe-ap", .password = "vibe-password"};
    launcher_as(vibe.ssid, vibe.password, XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(token_for(vibe.ssid, 1));
    stop_keep();
    launcher_as(NULL, NULL, XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);

    /* A requested provisioning boot does not fall back to it. */
    assert(xiaotai_kv_set_u8(SPACE, "provision", 1, WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_NONE);
    assert(!xiaotai_net_has_saved_credentials() && !token_for("", 0));
    stop_keep();
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
    import_unchanged(record, sizeof(record), NULL, NULL);

    /* The older string entries, and an unusable record: provisioning as before. */
    assert(xiaotai_kv_erase_space(IMPORT, WAIT) == XIAOTAI_OK);
    const xiaotai_net_credentials_t strings = fixture('s', 8);
    assert(xiaotai_kv_set_str(IMPORT, "ssid", strings.ssid, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str(IMPORT, "password", strings.password, WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(token_for(strings.ssid, 1));
    stop_keep();
    import_unchanged(NULL, 0, strings.ssid, strings.password);
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
    record[0] = 2;
    assert(xiaotai_kv_set(IMPORT, "credentials", record, sizeof(record), WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(!xiaotai_net_has_saved_credentials() && !token_for("", 0));
    stop_keep();
    import_unchanged(record, sizeof(record), strings.ssid, strings.password);
    xiaotai_kv_host_clear();
    puts("import namespace: read only, used while nothing is stored, after the launcher, never written");
}

static void forget_suppress_reimport(void)
{
    /* Memo #5 (PR #337): forgetting Wi-Fi credentials (factory reset / reprovision)
     * MUST persistently suppress auto-reimport of BOTH launcher_network and
     * read-only import_space (wifi_cfg) across reboot, without mutating import_space. */
    const xiaotai_net_credentials_t old = fixture('f', 10);
    uint8_t record[99] = {1};
    memcpy(record + 1, &old, sizeof(old));
    assert(xiaotai_kv_set(IMPORT, "credentials", record, sizeof(record), WAIT) == XIAOTAI_OK);

    static const xiaotai_net_credentials_t vibe = {.ssid = "vibe-ap", .password = "vibe-password"};
    launcher_as(vibe.ssid, vibe.password, XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(xiaotai_net_has_saved_credentials() && atomic_load(&launcher.calls) == 1);
    assert(token_for(vibe.ssid, 1));

    /* Forget credentials, simulate reboot (keep KV), and verify launcher + import_space
     * are BOTH persistently suppressed! */
    assert(xiaotai_net_forget_credentials() == XIAOTAI_OK);
    settle();
    assert(!xiaotai_net_has_saved_credentials());
    stop_keep();
    import_unchanged(record, sizeof(record), NULL, NULL);

    launcher_as(vibe.ssid, vibe.password, XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(!xiaotai_net_has_saved_credentials());
    assert(atomic_load(&launcher.calls) == 0);
    assert(!token_for("", 0));
    stop_keep();
    import_unchanged(record, sizeof(record), NULL, NULL);

    /* Same check with launcher absent and only import_space populated: STILL suppressed! */
    launcher_as(NULL, NULL, XIAOTAI_ERR_NOT_FOUND);
    start_import(SPACE, IMPORT);
    assert(!xiaotai_net_has_saved_credentials());
    assert(!token_for("", 0));

    /* Provisioning fresh credentials clears the suppression and persists normally. */
    const xiaotai_net_credentials_t own = fixture('n', 12);
    assert(xiaotai_net_set_credentials(&own) == XIAOTAI_OK);
    read_credentials(XIAOTAI_OK, &own);
    stop_keep();
    start_import(SPACE, IMPORT);
    assert(xiaotai_net_has_saved_credentials());
    assert(token_for(own.ssid, 1));
    stop();
    import_unchanged(NULL, 0, NULL, NULL);
    puts("forget suppress reimport: launcher and import_space persistently suppressed after forget");
}

static void import_v1_is(const uint8_t *record, size_t record_size)
{
    uint8_t blob[128];
    size_t size = sizeof(blob);
    assert(xiaotai_kv_get(IMPORT, "credentials_v1", blob, &size, WAIT) == XIAOTAI_OK);
    assert(size == record_size && !memcmp(blob, record, size));
}

/* The network 2.x keeps since v1.2.0, written out byte by byte: uint32 version,
 * ssid[33], password[65] and two bytes of padding, in place of the strings. */
static void import_2x_record(void)
{
    const xiaotai_net_credentials_t old = fixture('v', 10);
    uint8_t record[105] = {1};
    memcpy(record + 4, old.ssid, strlen(old.ssid));
    memcpy(record + 37, old.password, strlen(old.password));
    launcher_as(NULL, NULL, XIAOTAI_ERR_NOT_FOUND);

    /* Joined, never copied as ours, never touched: 2.x finds it after a rollback. */
    assert(xiaotai_kv_set(IMPORT, "credentials_v1", record, 104, WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(xiaotai_net_has_saved_credentials() && joined_with(old.ssid, old.password));
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_IMPORTED);
    read_credentials(XIAOTAI_ERR_NOT_FOUND, NULL);
    assert(xiaotai_net_forget_credentials() == XIAOTAI_OK);
    settle();
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_IMPORTED);
    stop_keep();
    import_v1_is(record, 104);
    import_unchanged(NULL, 0, NULL, NULL);

    /* An open network has an empty password. */
    memset(record + 37, 0, 65);
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set(IMPORT, "credentials_v1", record, 104, WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(joined_with(old.ssid, ""));
    stop_keep();
    memcpy(record + 37, old.password, strlen(old.password));

    /* 2.x never looked at the padding, so neither does the import. */
    memset(record + 102, 0xff, 2);
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set(IMPORT, "credentials_v1", record, 104, WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(joined_with(old.ssid, old.password));
    stop_keep();
    import_v1_is(record, 104);
    memset(record + 102, 0, 2);

    /* 2.x writes the record before it removes the strings, so it wins over them;
     * a record 2.x would reject never brings the older strings back. */
    const xiaotai_net_credentials_t strings = fixture('s', 8);
    for (unsigned bad = 0; bad < 10; ++bad) {
        uint8_t changed[105];
        memcpy(changed, record, sizeof(changed));
        size_t size = 104;
        if (bad == 1) changed[0] = 2;
        if (bad == 2) changed[3] = 1;
        if (bad == 3) memset(changed + 4, 'x', 33);
        if (bad == 4) changed[4] = 0;
        if (bad == 5) size = 103;
        if (bad == 6) size = 105;
        if (bad == 7) memset(changed + 38, 0, 64); /* one character */
        if (bad == 8) memset(changed + 44, 0, 58); /* seven */
        if (bad == 9) memset(changed + 37, 'x', 65); /* no terminator */
        assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
        assert(xiaotai_kv_set_str(IMPORT, "ssid", strings.ssid, WAIT) == XIAOTAI_OK);
        assert(xiaotai_kv_set_str(IMPORT, "password", strings.password, WAIT) == XIAOTAI_OK);
        assert(xiaotai_kv_set(IMPORT, "credentials_v1", changed, size, WAIT) == XIAOTAI_OK);
        start_import(SPACE, IMPORT);
        assert(xiaotai_net_has_saved_credentials() == (bad == 0));
        if (bad == 0) assert(joined_with(old.ssid, old.password));
        else assert(!token_for("", 0));
        stop_keep();
        import_v1_is(changed, size);
        import_unchanged(NULL, 0, strings.ssid, strings.password);
    }

    /* An entry of another type is no missing record either. */
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str(IMPORT, "credentials_v1", "text", WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(!xiaotai_net_has_saved_credentials() && !token_for("", 0));
    stop_keep();
    import_unchanged(NULL, 0, strings.ssid, strings.password);

    /* A record of 3.0 beside it wins; a cut one, or an entry of another type,
     * does not bring the 2.x record back. */
    const xiaotai_net_credentials_t newer = fixture('n', 9);
    uint8_t current[99] = {1};
    memcpy(current + 1, &newer, sizeof(newer));
    for (size_t size = sizeof(current); size >= sizeof(current) - 1U; --size) {
        assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
        assert(xiaotai_kv_erase_space(IMPORT, WAIT) == XIAOTAI_OK);
        assert(xiaotai_kv_set(IMPORT, "credentials_v1", record, 104, WAIT) == XIAOTAI_OK);
        assert(xiaotai_kv_set(IMPORT, "credentials", current, size, WAIT) == XIAOTAI_OK);
        start_import(SPACE, IMPORT);
        if (size == sizeof(current)) assert(joined_with(newer.ssid, newer.password));
        else assert(!xiaotai_net_has_saved_credentials() && !token_for("", 0));
        stop_keep();
        import_v1_is(record, 104);
        import_unchanged(current, size, NULL, NULL);
    }
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_erase_space(IMPORT, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set(IMPORT, "credentials_v1", record, 104, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str(IMPORT, "credentials", "text", WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(!xiaotai_net_has_saved_credentials() && !token_for("", 0));
    stop_keep();
    import_v1_is(record, 104);

    /* Only an import reads it: this engine's own namespace keeps its own rules. */
    assert(xiaotai_kv_erase_space(IMPORT, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set(SPACE, "credentials_v1", record, 104, WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(!xiaotai_net_has_saved_credentials() && !token_for("", 0));
    stop_keep();
    xiaotai_kv_host_clear();
    puts("import namespace: the record of 2.x is joined, read only, before the strings it replaced");
}

static void import_plain_is(const void *record, size_t record_size)
{
    uint8_t blob[128];
    size_t size = sizeof(blob);
    assert(xiaotai_kv_get(IMPORT, "wifi", blob, &size, WAIT) == XIAOTAI_OK);
    assert(size == record_size && !memcmp(blob, record, size));
}

/* Start with nothing of our own stored, then stop: joined with exactly this
 * network, or with none when expected is NULL. Never copied as ours. */
static void import_gives(const xiaotai_net_credentials_t *expected)
{
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(xiaotai_net_has_saved_credentials() == (expected != NULL));
    assert(xiaotai_net_live_boot_network() ==
           (expected ? XIAOTAI_LIVE_BOOT_NET_IMPORTED : XIAOTAI_LIVE_BOOT_NET_ERROR));
    if (expected) assert(joined_with(expected->ssid, expected->password));
    else assert(!token_for("", 0));
    read_credentials(XIAOTAI_ERR_NOT_FOUND, NULL);
    stop_keep();
}

/* The network firmware before 2.x kept: ssid[33] and password[65] in one entry
 * "wifi", without a version, written out byte by byte. */
static void import_plain_record(void)
{
    const xiaotai_net_credentials_t old = fixture('p', 10);
    uint8_t record[99] = {0};
    memcpy(record, old.ssid, strlen(old.ssid));
    memcpy(record + 33, old.password, strlen(old.password));
    launcher_as(NULL, NULL, XIAOTAI_ERR_NOT_FOUND);

    /* Joined, never copied as ours, never touched: a rollback still finds it. */
    assert(xiaotai_kv_set(IMPORT, "wifi", record, 98, WAIT) == XIAOTAI_OK);
    import_gives(&old);
    import_plain_is(record, 98);
    import_unchanged(NULL, 0, NULL, NULL);

    /* That firmware's read rule: every password length it could store, the
     * short ones included, and the longest SSID. */
    static const size_t lengths[] = {0, 1, 7, 8, 63, 64};
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i) {
        xiaotai_net_credentials_t any = fixture('q', lengths[i]);
        if (i + 1U == sizeof(lengths) / sizeof(lengths[0])) memset(any.ssid, 'q', 32);
        assert(xiaotai_kv_set(IMPORT, "wifi", &any, sizeof(any), WAIT) == XIAOTAI_OK);
        import_gives(&any);
        import_plain_is(&any, sizeof(any));
    }

    /* A record it could not have written gives no network, and stays as it is. */
    for (unsigned bad = 0; bad < 5; ++bad) {
        uint8_t changed[99];
        memcpy(changed, record, sizeof(changed));
        size_t size = 98;
        if (bad == 0) changed[0] = 0;
        if (bad == 1) memset(changed, 'x', 33);      /* no terminator */
        if (bad == 2) memset(changed + 33, 'x', 65); /* no terminator */
        if (bad == 3) size = 97;
        if (bad == 4) size = 99;
        assert(xiaotai_kv_set(IMPORT, "wifi", changed, size, WAIT) == XIAOTAI_OK);
        import_gives(NULL);
        import_plain_is(changed, size);
    }
    assert(xiaotai_kv_erase_space(IMPORT, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str(IMPORT, "wifi", "text", WAIT) == XIAOTAI_OK);
    import_gives(NULL);

    /* Read failures: of the record itself, and of an entry that comes before it. */
    assert(xiaotai_kv_erase_space(IMPORT, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set(IMPORT, "wifi", record, 98, WAIT) == XIAOTAI_OK);
    static const char *const failing[] = {"wifi", "credentials", "credentials_v1", "ssid", "password"};
    for (size_t i = 0; i < sizeof(failing) / sizeof(failing[0]); ++i) {
        assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
        xiaotai_kv_host_fail_key(failing[i], XIAOTAI_FAIL);
        start_import(SPACE, IMPORT);
        assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_ERROR);
        assert(!token_for("", 0));
        xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
        stop_keep();
        import_plain_is(record, 98);
    }
    import_gives(&old);

    /* A mistyped string still permits the legacy raw join, not an absence verdict. */
    assert(xiaotai_kv_set(IMPORT, "ssid", "x", 1, WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(joined_with(old.ssid, old.password));
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_ERROR);
    stop_keep();

    /* Anything a later firmware kept there wins, usable or not. */
    const xiaotai_net_credentials_t newer = fixture('n', 9);
    uint8_t current[99] = {1}, v1[104] = {1};
    memcpy(current + 1, &newer, sizeof(newer));
    memcpy(v1 + 4, &newer, sizeof(newer));
    for (unsigned kind = 0; kind < 8; ++kind) {
        assert(xiaotai_kv_erase_space(IMPORT, WAIT) == XIAOTAI_OK);
        assert(xiaotai_kv_set(IMPORT, "wifi", record, 98, WAIT) == XIAOTAI_OK);
        current[0] = v1[0] = kind & 1U ? 2 : 1;
        const xiaotai_net_credentials_t *expected = kind & 1U ? NULL : &newer;
        if (kind / 2U == 0) assert(xiaotai_kv_set(IMPORT, "credentials", current, 99, WAIT) == XIAOTAI_OK);
        if (kind / 2U == 1) assert(xiaotai_kv_set(IMPORT, "credentials_v1", v1, 104, WAIT) == XIAOTAI_OK);
        if (kind / 2U == 2) {
            assert(xiaotai_kv_set_str(IMPORT, "ssid", newer.ssid, WAIT) == XIAOTAI_OK);
            assert(xiaotai_kv_set_str(IMPORT, "password", kind & 1U ? "short" : newer.password, WAIT) == XIAOTAI_OK);
        }
        if (kind / 2U == 3) { /* half of the two strings */
            if (kind & 1U) assert(xiaotai_kv_set_str(IMPORT, "password", newer.password, WAIT) == XIAOTAI_OK);
            else assert(xiaotai_kv_set_str(IMPORT, "ssid", newer.ssid, WAIT) == XIAOTAI_OK);
            expected = NULL;
        }
        import_gives(expected);
        import_plain_is(record, 98);
    }

    /* Forgetting holds across restarts, and the record is still there. */
    assert(xiaotai_kv_erase_space(IMPORT, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set(IMPORT, "wifi", record, 98, WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(joined_with(old.ssid, old.password));
    assert(xiaotai_net_forget_credentials() == XIAOTAI_OK);
    stop_keep();
    start_import(SPACE, IMPORT);
    assert(!xiaotai_net_has_saved_credentials() && !token_for("", 0));
    stop_keep();
    import_plain_is(record, 98);

    /* Only an import looks for it: our own record namespace keeps its own rules. */
    assert(xiaotai_kv_erase_space(IMPORT, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_erase_space(SPACE, WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set(SPACE, "wifi", record, 98, WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(!xiaotai_net_has_saved_credentials() && !token_for("", 0));
    stop_keep();
    xiaotai_kv_host_clear();
    puts("import namespace: the record of firmware before 2.x is joined last of all, read only");
}

static xiaotai_err_t boot_expected;

static void check_boot(xiaotai_err_t expected)
{
    assert(xiaotai_net_live_boot_wifi_saved(NULL) == XIAOTAI_ERR_INVALID_ARG);
    for (unsigned i = 0; i < 2; ++i) {
        bool saved = i != 0;
        const xiaotai_err_t err = xiaotai_net_live_boot_wifi_saved(&saved);
        if (expected == XIAOTAI_OK || expected == XIAOTAI_ERR_NOT_FOUND) {
            assert(err == XIAOTAI_OK && saved == (expected == XIAOTAI_OK));
        } else {
            assert(err == expected && saved == (i != 0));
        }
    }
}

static xiaotai_err_t boot_init(void)
{
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_PENDING);
    check_boot(XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_engine_net_init() == XIAOTAI_OK);
    check_boot(boot_expected);
    assert(xiaotai_net_live_boot_network() ==
           (boot_expected == XIAOTAI_OK ? XIAOTAI_LIVE_BOOT_NET_SAVED :
            boot_expected == XIAOTAI_ERR_NOT_FOUND ? XIAOTAI_LIVE_BOOT_NET_PENDING : XIAOTAI_LIVE_BOOT_NET_ERROR));
    /* Change storage availability: the query must not repeat the read. */
    xiaotai_kv_host_fail_open_space(SPACE, XIAOTAI_ERR_BUSY);
    check_boot(boot_expected);
    xiaotai_kv_host_fail_open_space(NULL, XIAOTAI_OK);
    return XIAOTAI_OK;
}

static void boot_start(void)
{
    xiaotai_engine_net_start();
    check_boot(XIAOTAI_ERR_INVALID_STATE);
}

static void boot_case(xiaotai_err_t expected, const char *fallback)
{
    static const xiaotai_module_t probe = {.name = "net", .init = boot_init, .start = boot_start};
    static const xiaotai_module_t *const list[] = {&probe};
    static const xiaotai_framework_config_t config = {.modules = list, .module_count = 1};
    const xiaotai_net_config_t cfg = {.space = SPACE, .import_space = "wifi_cfg"};
    boot_expected = expected;
    assert(xiaotai_net_configure(&cfg) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&config) == XIAOTAI_OK);
    settle();
    if (fallback) assert(token_for(fallback, 1));
    if (expected != XIAOTAI_OK && expected != XIAOTAI_ERR_NOT_FOUND)
        assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_ERROR);
    stop();
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_PENDING);
    check_boot(XIAOTAI_ERR_INVALID_STATE);
}

static void boot_wifi(void)
{
    launcher_as("launcher", "password", XIAOTAI_OK);
    boot_case(XIAOTAI_ERR_NOT_FOUND, "launcher");
    static const char *const flags[] = {"provision", "no_import"};
    for (size_t i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
        assert(xiaotai_kv_set_u8(SPACE, flags[i], 0, WAIT) == XIAOTAI_OK);
        xiaotai_kv_host_fail_key(flags[i], XIAOTAI_ERR_TIMEOUT);
        start_import(SPACE, IMPORT);
        assert(!token_for("", 0));
        assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_ERROR);
        xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
        stop();
    }
    assert(xiaotai_kv_set_str(SPACE, "ssid", "incomplete", WAIT) == XIAOTAI_OK);
    boot_case(XIAOTAI_FAIL, "launcher");
    launcher_as(NULL, NULL, XIAOTAI_FAIL);
    assert(xiaotai_kv_set_str(IMPORT, "ssid", "import", WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str(IMPORT, "password", "password", WAIT) == XIAOTAI_OK);
    start_import(SPACE, IMPORT);
    assert(token_for("import", 1));
    assert(xiaotai_net_live_boot_network() == XIAOTAI_LIVE_BOOT_NET_ERROR);
    stop();
    launcher_as(NULL, NULL, XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_kv_set_str("wifi_cfg", "ssid", "import", WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str("wifi_cfg", "password", "password", WAIT) == XIAOTAI_OK);
    boot_case(XIAOTAI_ERR_NOT_FOUND, "import");
    assert(xiaotai_kv_set_str(SPACE, "ssid", "primary", WAIT) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str(SPACE, "password", "password", WAIT) == XIAOTAI_OK);
    boot_case(XIAOTAI_OK, NULL);
    xiaotai_kv_host_fail_open_space(SPACE, XIAOTAI_ERR_TIMEOUT);
    boot_case(XIAOTAI_ERR_TIMEOUT, NULL);
    assert(xiaotai_kv_set(SPACE, "credentials", "x", 1, WAIT) == XIAOTAI_OK);
    boot_case(XIAOTAI_ERR_INVALID_SIZE, NULL);
    assert(xiaotai_kv_set_str(SPACE, "ssid", "incomplete", WAIT) == XIAOTAI_OK);
    boot_case(XIAOTAI_FAIL, NULL);
    assert(xiaotai_kv_set_str(SPACE, "password", "orphaned", WAIT) == XIAOTAI_OK);
    boot_case(XIAOTAI_FAIL, NULL);
    assert(xiaotai_kv_set(SPACE, "ssid", "x", 1, WAIT) == XIAOTAI_OK);
    boot_case(XIAOTAI_ERR_INVALID_ARG, NULL);
}

int main(int argc, char **argv)
{
    assert(xiaotai_kv_init() == XIAOTAI_OK);
    assert(xiaotai_signal_init(&owner_sync_signal) == XIAOTAI_OK);
    if (argc == 1) {
        lengths();
        boot_wifi();
        flags_and_record();
    } else if (!strcmp(argv[1], "plain")) plain();
    else if (!strcmp(argv[1], "serial")) serial();
    else if (!strcmp(argv[1], "timeout")) timeout();
    else if (!strcmp(argv[1], "launcher")) launcher_fallback();
    else if (!strcmp(argv[1], "import")) import_read_only();
    else if (!strcmp(argv[1], "import_2x")) import_2x_record();
    else if (!strcmp(argv[1], "import_plain")) import_plain_record();
    else if (!strcmp(argv[1], "forget_suppress")) forget_suppress_reimport();
    else if (!strcmp(argv[1], "history")) history_record(4);
    else if (!strcmp(argv[1], "history_492")) history_record(5);
    else if (!strcmp(argv[1], "legacy_failures")) record_failures();
    else if (!strcmp(argv[1], "legacy_history_failures")) history_write_failures();
    else if (argc == 3 && !strcmp(argv[1], "history_bad")) incompatible_history((unsigned)atoi(argv[2]));
    else assert(false);
    xiaotai_signal_deinit(&owner_sync_signal);
    return 0;
}
