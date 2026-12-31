// SPDX-License-Identifier: MIT
/* Host regression tests for L4a read-only network snapshot projection
 * (net/src/live_network.c + net/src/state.c):
 *   1. Provider signature & NULL / pre-init contract.
 *   2. Full field projection: generation, up, ipv4 (IPv4 vs IPv6-only), held,
 *      pending, all provisioning states -> xiaotai_ui_setup_state_t.
 *   3. String bounds, UTF-8 boundary truncation, NUL termination, OFF clearing,
 *      and zero credential leakage.
 *   4. Nonblocking contention (XIAOTAI_ERR_BUSY) leaving *out untouched.
 *   5. Real xiaotai_net engine lifecycle (provisioning, IPv4 up, disconnect->held,
 *      retry->new generation).
 *   6. Concurrent writer/reader consistency stress test. */
#include "live_network.h"
#include "internal.h"
#include "xiaotai/net_link.h"
#include "xiaotai/net_live.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal.h"
#include "xiaotai/net.h"
#include "xiaotai/net_driver.h"
#include "xiaotai/port/os.h"
#include "xiaotai_net_host.h"

#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

/* Optional individual profile selection must not add a required host
 * provider. Only inspect the declarations, never link or take a live handle. */
_Static_assert(XIAOTAI_NET_PROFILE_SCAN == 1 && XIAOTAI_NET_PROFILE_CONNECT == 2 &&
               XIAOTAI_NET_PROFILE_REUSE == 3 && XIAOTAI_NET_PROFILE_FORGET == 4,
               "profile operations");
_Static_assert(sizeof(((xiaotai_net_profiles_t *)0)->revision) == 8 &&
               sizeof(((xiaotai_net_profiles_t *)0)->forget_sequence) == 8 &&
               sizeof(((xiaotai_net_profiles_t *)0)->rejected_sequence) == 8 &&
               sizeof(((xiaotai_net_profile_request_t *)0)->revision) == 8, "profile generations");
_Static_assert(sizeof(((xiaotai_net_profiles_t *)0)->current) == XIAOTAI_NET_SSID_MAX + 1 &&
               sizeof(((xiaotai_net_profiles_t *)0)->candidate) == XIAOTAI_NET_SSID_MAX + 1,
               "profile names");
#define PROFILE_FIELD(type, field, expected) \
    _Static_assert(_Generic(&((type *)0)->field, expected *: 1, default: 0), #type "." #field)
#define PROFILE_RESULT(field, expected) PROFILE_FIELD(xiaotai_net_profiles_t, field, expected)
PROFILE_RESULT(revision, uint64_t);
PROFILE_RESULT(scan_sequence, uint64_t);
PROFILE_RESULT(connect_sequence, uint64_t);
PROFILE_RESULT(forget_sequence, uint64_t);
PROFILE_RESULT(rejected_sequence, uint64_t);
PROFILE_RESULT(scan_error, xiaotai_err_t);
PROFILE_RESULT(connect_error, xiaotai_err_t);
PROFILE_RESULT(forget_error, xiaotai_err_t);
PROFILE_RESULT(current_security, xiaotai_net_security_t);
PROFILE_RESULT(candidate_security, xiaotai_net_security_t);
PROFILE_RESULT(count, uint16_t);
PROFILE_RESULT(scanning, bool);
PROFILE_RESULT(connecting, bool);
PROFILE_RESULT(automatic, bool);
PROFILE_FIELD(xiaotai_net_profile_request_t, revision, uint64_t);
PROFILE_FIELD(xiaotai_net_profile_request_t, op, xiaotai_net_profile_op_t);
PROFILE_FIELD(xiaotai_net_profile_request_t, security, xiaotai_net_security_t);
PROFILE_FIELD(xiaotai_net_profile_request_t, hidden, bool);
PROFILE_FIELD(xiaotai_net_profile_request_t, allow_current, bool);
PROFILE_FIELD(xiaotai_net_profile_request_t, credentials, xiaotai_net_credentials_t);
#undef PROFILE_RESULT
#undef PROFILE_FIELD
_Static_assert(sizeof(XIAOTAI_EVENT_NET_PROFILES) == sizeof("net.profiles"), "profile event name");
_Static_assert(sizeof(xiaotai_net_profiles_t) <= 144 &&
               sizeof(xiaotai_net_profile_request_t) <= 128, "bounded profiles");
_Static_assert(_Generic(&xiaotai_net_profiles, xiaotai_err_t (*)(xiaotai_net_profiles_t *): 1,
                        default: 0), "profile summary signature");
_Static_assert(_Generic(&xiaotai_net_profile_row, xiaotai_err_t (*)(uint64_t, uint16_t,
                        xiaotai_net_network_t *, bool *): 1, default: 0), "profile row signature");
_Static_assert(_Generic(&xiaotai_net_profile_submit, xiaotai_err_t (*)(const xiaotai_net_profile_request_t *): 1,
                        default: 0), "profile submission signature");

/* Compile-time signature check against frozen net_live.h */
_Static_assert(_Generic(&xiaotai_net_live_snapshot, xiaotai_live_snapshot_fn: 1, default: 0),
               "snapshot signature");

static xiaotai_network_t s_part = {
    .desc = {
        .kind = XIAOTAI_NETWORK_WIFI,
        .provisioning = XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL,
    },
};

size_t xiaotai_hal_network_count(void) { return 1U; }
const xiaotai_network_t *xiaotai_hal_network(size_t index) { return index == 0U ? &s_part : NULL; }

static xiaotai_err_t fake_portal_start(uint32_t ipv4)
{
    (void)ipv4;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_portal_stop(void) { return XIAOTAI_OK; }

static void test_provider_and_pre_init(void)
{
    xiaotai_live_snapshot_fn fn = xiaotai_net_live_snapshot;
    assert(fn == xiaotai_net_live_snapshot);
    assert(fn(NULL) == XIAOTAI_ERR_INVALID_ARG);

    xiaotai_live_network_t out;
    memset(&out, 0xA5, sizeof(out));
    assert(fn(&out) == XIAOTAI_OK);
    assert(out.generation == 0U);
    assert(!out.up && !out.ipv4 && !out.held && !out.pending);
    assert(out.provisioning == XIAOTAI_UI_SETUP_OFF);
    assert(out.setup_name[0] == '\0');
    assert(out.setup_address[0] == '\0');
}

static void test_bringup_fault(void)
{
    xiaotai_net_status_t st = {
        .state = XIAOTAI_NET_BLOCKED,
        .prepare = {.stage = XIAOTAI_NET_PREPARE_FAILED, .fault = XIAOTAI_NET_FAULT_UNSUPPORTED, .error = 263},
    };
    xiaotai_net_provision_status_t pv = {0};
    xiaotai_live_network_t out;
    net_live_project(&st, &pv, &out);
    assert(out.net_fault == XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED);
    for (unsigned i = XIAOTAI_NET_FAULT_NONE; i <= XIAOTAI_NET_FAULT_ERROR; ++i) {
        st.prepare.fault = (xiaotai_net_fault_t)i;
        net_live_project(&st, &pv, &out);
        assert(out.net_fault == i);
    }
    st.prepare.fault = (xiaotai_net_fault_t)258; /* Must not truncate to UNSUPPORTED. */
    net_live_project(&st, &pv, &out);
    assert(out.net_fault == XIAOTAI_LIVE_NET_FAULT_ERROR);

    st.prepare.fault = XIAOTAI_NET_FAULT_NO_LINK;
    for (unsigned i = XIAOTAI_NET_STOPPED; i <= XIAOTAI_NET_HELD; ++i) {
        st.state = (xiaotai_net_state_t)i;
        pv.state = i == XIAOTAI_NET_UNCONFIGURED ? XIAOTAI_NET_PROVISION_OPEN : XIAOTAI_NET_PROVISION_CLOSED;
        net_live_project(&st, &pv, &out);
        assert(out.net_fault == (i == XIAOTAI_NET_BLOCKED ? XIAOTAI_LIVE_NET_FAULT_NO_LINK :
                                                           XIAOTAI_LIVE_NET_FAULT_NONE));
    }
}

static void test_field_projection_and_truncation(void)
{
    xiaotai_net_status_t st = {0};
    xiaotai_net_provision_status_t pv = {0};
    xiaotai_live_network_t out;

    /* UP with IPv4 */
    st.state = XIAOTAI_NET_UP;
    st.generation = 42U;
    st.ipv4 = 0x0102A8C0U;
    st.control_pending = false;
    pv.state = XIAOTAI_NET_PROVISION_CLOSED;
    strcpy(pv.ap_ssid, "SHOULD_BE_CLEARED");
    strcpy(pv.url, "http://192.168.6.1");
    strcpy(pv.ap_password, "super-secret-pass");
    strcpy(pv.ssid, "HomeWifi");
    net_live_project(&st, &pv, &out);
    assert(out.generation == 42U);
    assert(out.up && out.ipv4 && !out.held && !out.pending);
    assert(out.provisioning == XIAOTAI_UI_SETUP_OFF);
    /* When OFF, setup_name and setup_address MUST be empty & zeroed */
    for (size_t i = 0; i < sizeof(out.setup_name); ++i) assert(out.setup_name[i] == '\0');
    for (size_t i = 0; i < sizeof(out.setup_address); ++i) assert(out.setup_address[i] == '\0');

    /* UP with IPv6 only (ipv4 == 0) */
    st.ipv4 = 0U;
    st.ipv6_valid = true;
    net_live_project(&st, &pv, &out);
    assert(out.generation == 42U && out.up && !out.ipv4 && !out.held);

    /* HELD with control_pending = true, then false */
    st.state = XIAOTAI_NET_HELD;
    st.generation = 99U; /* stale generation field must project as 0 when not UP */
    st.ipv4 = 0x0102A8C0U;
    st.control_pending = true;
    net_live_project(&st, &pv, &out);
    assert(out.generation == 0U && !out.up && !out.ipv4 && out.held && out.pending);
    st.control_pending = false;
    net_live_project(&st, &pv, &out);
    assert(out.generation == 0U && !out.up && !out.ipv4 && out.held && !out.pending);

    /* All provisioning state mappings */
    const struct {
        xiaotai_net_provision_state_t in;
        uint8_t expect;
    } map[] = {
        {XIAOTAI_NET_PROVISION_CLOSED, XIAOTAI_UI_SETUP_OFF},
        {XIAOTAI_NET_PROVISION_OPENING, XIAOTAI_UI_SETUP_WAITING},
        {XIAOTAI_NET_PROVISION_OPEN, XIAOTAI_UI_SETUP_WAITING},
        {XIAOTAI_NET_PROVISION_VERIFYING, XIAOTAI_UI_SETUP_CONNECTING},
        {XIAOTAI_NET_PROVISION_REJECTED, XIAOTAI_UI_SETUP_REJECTED},
        {XIAOTAI_NET_PROVISION_STORING, XIAOTAI_UI_SETUP_SAVING},
        {XIAOTAI_NET_PROVISION_STORE_FAILED, XIAOTAI_UI_SETUP_SAVE_FAILED},
        {XIAOTAI_NET_PROVISION_DONE, XIAOTAI_UI_SETUP_DONE},
        {XIAOTAI_NET_PROVISION_CLOSING, XIAOTAI_UI_SETUP_OFF},
        {(xiaotai_net_provision_state_t)99, XIAOTAI_UI_SETUP_OFF},
    };
    strcpy(pv.ap_ssid, "XiaoTai-1234");
    strcpy(pv.url, "http://192.168.6.1");
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        pv.state = map[i].in;
        net_live_project(&st, &pv, &out);
        assert(out.provisioning == map[i].expect);
        if (map[i].expect == XIAOTAI_UI_SETUP_OFF) {
            assert(out.setup_name[0] == '\0' && out.setup_address[0] == '\0');
        } else {
            assert(strcmp(out.setup_name, "XiaoTai-1234") == 0);
            assert(strcmp(out.setup_address, "http://192.168.6.1") == 0);
        }
    }

    /* Boundary: exact max ASCII lengths + unterminated source arrays (no OOB read) */
    pv.state = XIAOTAI_NET_PROVISION_OPEN;
    memset(pv.ap_ssid, 'N', sizeof(pv.ap_ssid));   /* 33 'N' bytes, NO NUL */
    memset(pv.url, 'U', sizeof(pv.url));           /* 48 'U' bytes, NO NUL */
    net_live_project(&st, &pv, &out);
    assert(out.setup_name[XIAOTAI_LIVE_SETUP_NAME_MAX - 1U] == '\0');
    assert(strlen(out.setup_name) == XIAOTAI_LIVE_SETUP_NAME_MAX - 1U);
    assert(out.setup_address[XIAOTAI_LIVE_SETUP_ADDRESS_MAX - 1U] == '\0');
    assert(strlen(out.setup_address) == XIAOTAI_LIVE_SETUP_ADDRESS_MAX - 1U);

    /* UTF-8 multi-byte boundary truncation: 30 ASCII + 3-byte Chinese char "小" (E5 B0 8F) */
    memset(pv.ap_ssid, 'A', 30);
    pv.ap_ssid[30] = (char)0xE5;
    pv.ap_ssid[31] = (char)0xB0;
    pv.ap_ssid[32] = (char)0x8F; /* 33 bytes, cut at 32 would split 3-byte UTF-8 */
    /* 45 ASCII + 4-byte emoji F0 9F 98 80 -> cut at 47 would split 4-byte UTF-8 */
    memset(pv.url, 'h', 45);
    pv.url[45] = (char)0xF0;
    pv.url[46] = (char)0x9F;
    pv.url[47] = (char)0x98;
    net_live_project(&st, &pv, &out);
    assert(strlen(out.setup_name) == 30U);
    assert(out.setup_name[30] == '\0' && out.setup_name[31] == '\0' && out.setup_name[32] == '\0');
    assert(strlen(out.setup_address) == 45U);
    assert(out.setup_address[45] == '\0' && out.setup_address[46] == '\0' && out.setup_address[47] == '\0');

    /* Complete multi-byte UTF-8 that fits exactly: 29 ASCII + 3-byte "小" = 32 bytes */
    memset(pv.ap_ssid, 'B', 29);
    pv.ap_ssid[29] = (char)0xE5;
    pv.ap_ssid[30] = (char)0xB0;
    pv.ap_ssid[31] = (char)0x8F;
    pv.ap_ssid[32] = '\0';
    net_live_project(&st, &pv, &out);
    assert(strlen(out.setup_name) == 32U);
    assert((unsigned char)out.setup_name[29] == 0xE5 &&
           (unsigned char)out.setup_name[30] == 0xB0 &&
           (unsigned char)out.setup_name[31] == 0x8F &&
           out.setup_name[32] == '\0');
}

typedef struct {
    xiaotai_signal_t locked;
    xiaotai_signal_t release;
} hold_lock_arg_t;

static void *hold_snapshot_lock_thread(void *p)
{
    hold_lock_arg_t *arg = (hold_lock_arg_t *)p;
    (void)net_status_edit();
    xiaotai_signal_give(&arg->locked);
    assert(xiaotai_signal_take(&arg->release, 3000));
    net_snapshot_cancel();
    return NULL;
}

enum { STRESS_READERS = 2 };

typedef struct {
    atomic_bool stop;
    atomic_uint ok_reads;
    atomic_uint busy_reads;
    atomic_uint held_readers;
    atomic_uint up_after_held_readers;
    atomic_bool failed;
} stress_state_t;

static void wait_for_readers(const atomic_uint *count)
{
    const int64_t deadline = xiaotai_time_us() + 3000000LL;
    while (atomic_load(count) < STRESS_READERS && xiaotai_time_us() < deadline) {
        xiaotai_delay_ms(1);
    }
    assert(atomic_load(count) == STRESS_READERS);
}

static void *stress_writer_thread(void *p)
{
    stress_state_t *st = (stress_state_t *)p;
    for (uint32_t i = 1; i <= 1500U && !atomic_load(&st->stop); ++i) {
        xiaotai_net_status_t *ns = net_status_edit();
        if (i & 1U) {
            ns->state = XIAOTAI_NET_UP;
            ns->generation = i;
            ns->ipv4 = 0x0A000001U;
            ns->control_pending = false;
            net_state->provision.state = XIAOTAI_NET_PROVISION_CLOSED;
            net_state->provision.ap_ssid[0] = '\0';
            net_state->provision.url[0] = '\0';
        } else {
            ns->state = XIAOTAI_NET_HELD;
            ns->generation = 0U;
            ns->ipv4 = 0U;
            ns->control_pending = (i % 4U) == 0U;
            net_state->provision.state = XIAOTAI_NET_PROVISION_OPEN;
            strcpy(net_state->provision.ap_ssid, "XiaoTai-AP");
            strcpy(net_state->provision.url, "http://192.168.6.1");
        }
        net_snapshot_cancel();
        /* The engine starts UP. Require both readers to validate our first
         * HELD -> UP transition before the remaining writes run freely.
         * Wait only after unlocking so try-read can make progress. */
        if (i == 2U) wait_for_readers(&st->held_readers);
        if (i == 3U) wait_for_readers(&st->up_after_held_readers);
    }
    atomic_store(&st->stop, true);
    return NULL;
}

static void *stress_reader_thread(void *p)
{
    stress_state_t *st = (stress_state_t *)p;
    bool saw_held = false;
    bool saw_up_after_held = false;
    xiaotai_live_network_t sentinel;
    memset(&sentinel, 0x5A, sizeof(sentinel));
    sentinel.generation = 0xDEADBEEFU;

    while (!atomic_load(&st->stop)) {
        xiaotai_live_network_t out = sentinel;
        xiaotai_err_t err = xiaotai_net_live_snapshot(&out);
        if (err == XIAOTAI_ERR_BUSY) {
            if (memcmp(&out, &sentinel, sizeof(out)) != 0) {
                atomic_store(&st->failed, true);
                return NULL;
            }
            atomic_fetch_add(&st->busy_reads, 1U);
            continue;
        }
        if (err != XIAOTAI_OK) {
            atomic_store(&st->failed, true);
            return NULL;
        }
        /* Consistency invariants across status + provision pair */
        if (out.setup_name[XIAOTAI_LIVE_SETUP_NAME_MAX - 1U] != '\0' ||
            out.setup_address[XIAOTAI_LIVE_SETUP_ADDRESS_MAX - 1U] != '\0') {
            atomic_store(&st->failed, true);
            return NULL;
        }
        if (out.up) {
            if (!out.ipv4 || out.generation == 0U || out.held || out.pending ||
                out.provisioning != XIAOTAI_UI_SETUP_OFF ||
                out.setup_name[0] != '\0' || out.setup_address[0] != '\0') {
                atomic_store(&st->failed, true);
                return NULL;
            }
            if (saw_held && !saw_up_after_held) {
                saw_up_after_held = true;
                atomic_fetch_add(&st->up_after_held_readers, 1U);
            }
        } else if (out.held) {
            if (out.ipv4 || out.generation != 0U ||
                out.provisioning != XIAOTAI_UI_SETUP_WAITING ||
                strcmp(out.setup_name, "XiaoTai-AP") != 0 ||
                strcmp(out.setup_address, "http://192.168.6.1") != 0) {
                atomic_store(&st->failed, true);
                return NULL;
            }
            if (!saw_held) {
                saw_held = true;
                atomic_fetch_add(&st->held_readers, 1U);
            }
        } else {
            atomic_store(&st->failed, true);
            return NULL;
        }
        atomic_fetch_add(&st->ok_reads, 1U);
    }
    return NULL;
}

static bool wait_snapshot(bool (*pred)(const xiaotai_live_network_t *), xiaotai_live_network_t *out)
{
    int64_t deadline = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < deadline) {
        xiaotai_err_t err = xiaotai_net_live_snapshot(out);
        if (err == XIAOTAI_OK && pred(out)) return true;
        assert(err == XIAOTAI_OK || err == XIAOTAI_ERR_BUSY);
        xiaotai_delay_ms(2);
    }
    return false;
}

static bool is_setup_open(const xiaotai_live_network_t *n)
{
    return n->provisioning == XIAOTAI_UI_SETUP_WAITING && n->setup_name[0] != '\0' && n->setup_address[0] != '\0';
}

static bool is_up_ipv4_settled(const xiaotai_live_network_t *n)
{
    /* publish_address commits UP before it closes provisioning. */
    return n->up && n->ipv4 && n->generation > 0U && !n->pending &&
           n->provisioning == XIAOTAI_UI_SETUP_OFF;
}

static bool is_held_settled(const xiaotai_live_network_t *n) { return n->held && !n->pending; }

static uint32_t last_join_token(void)
{
    xiaotai_net_host_record_t recs[XIAOTAI_NET_HOST_RECORDS_MAX];
    const size_t n = xiaotai_net_host_records(recs, XIAOTAI_NET_HOST_RECORDS_MAX);
    uint32_t tok = 0U;
    for (size_t i = 0; i < n; ++i) {
        if (recs[i].call == XIAOTAI_NET_HOST_JOIN) tok = recs[i].token;
    }
    return tok;
}

static void fw_restart(void) {}

static void test_engine_lifecycle_contention_and_concurrency(void)
{
    xiaotai_net_host_reset();
    const uint8_t mac[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0x12, 0x34};
    xiaotai_net_host_set_mac(XIAOTAI_OK, mac);

    static const net_provision_portal_io_t portal_io = {
        .server_start = fake_portal_start,
        .server_stop = fake_portal_stop,
        .dns_start = fake_portal_start,
        .dns_stop = fake_portal_stop,
    };
    static const xiaotai_module_t net = {
        .name = "net",
        .init = xiaotai_engine_net_init,
        .start = xiaotai_engine_net_start,
    };
    const xiaotai_module_t *mods[] = {&net};
    const xiaotai_framework_config_t fcfg = {
        .modules = mods,
        .module_count = 1,
        .restart = fw_restart,
    };
    assert(xiaotai_net_configure(&(xiaotai_net_config_t){.ap_prefix = "XiaoTai-"}) == XIAOTAI_OK);
    assert(net_provision_portal_register(&portal_io) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&fcfg) == XIAOTAI_OK);

    /* Unconfigured -> portal provisioning opens */
    xiaotai_live_network_t snap = {0};
    assert(wait_snapshot(is_setup_open, &snap));
    assert(!snap.up && !snap.ipv4 && !snap.held && snap.generation == 0U);
    assert(strcmp(snap.setup_name, "XiaoTai-1234") == 0);
    assert(strcmp(snap.setup_address, "http://192.168.6.1") == 0);

    /* Nonblocking contention check: hold snapshot lock on another thread */
    hold_lock_arg_t harg;
    assert(xiaotai_signal_init(&harg.locked) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&harg.release) == XIAOTAI_OK);
    pthread_t hth;
    assert(pthread_create(&hth, NULL, hold_snapshot_lock_thread, &harg) == 0);
    assert(xiaotai_signal_take(&harg.locked, 3000));

    xiaotai_live_network_t sentinel;
    memset(&sentinel, 0xA5, sizeof(sentinel));
    sentinel.generation = 0x12345678U;
    strcpy(sentinel.setup_name, "KEEP_ME");
    strcpy(sentinel.setup_address, "KEEP_ADDR");
    xiaotai_live_network_t probe = sentinel;
    xiaotai_net_link_info_t link, saved_link;
    memset(&link, 0xa5, sizeof link);
    memcpy(&saved_link, &link, sizeof link);
    assert(xiaotai_net_link_snapshot(&link) == XIAOTAI_ERR_BUSY);
    assert(!memcmp(&link, &saved_link, sizeof link));
    assert(xiaotai_net_live_snapshot(&probe) == XIAOTAI_ERR_BUSY);
    assert(memcmp(&probe, &sentinel, sizeof(probe)) == 0);

    xiaotai_signal_give(&harg.release);
    assert(pthread_join(hth, NULL) == 0);
    xiaotai_signal_deinit(&harg.locked);
    xiaotai_signal_deinit(&harg.release);

    /* Provide credentials and bring link UP with IPv4 */
    xiaotai_net_host_step_t join_ok = {
        .result = XIAOTAI_OK,
        .event_count = 2,
        .events = {
            {.kind = XIAOTAI_NET_DRIVER_JOINED, .ssid = "TestNet"},
            {.kind = XIAOTAI_NET_DRIVER_ADDRESS, .ipv4 = 0x0501A8C0U},
        },
    };
    assert(xiaotai_net_host_step(XIAOTAI_NET_HOST_JOIN, &join_ok) == XIAOTAI_OK);
    xiaotai_net_credentials_t creds = {.ssid = "TestNet", .password = "password123"};
    assert(xiaotai_net_set_credentials(&creds) == XIAOTAI_OK);
    assert(xiaotai_net_retry() == XIAOTAI_OK);
    assert(wait_snapshot(is_up_ipv4_settled, &snap));
    const uint32_t gen1 = snap.generation;
    const uint32_t join1_token = last_join_token();
    assert(join1_token > 0U);
    assert(gen1 > 0U && snap.up && snap.ipv4 && !snap.held && !snap.pending);
    assert(snap.provisioning == XIAOTAI_UI_SETUP_OFF);
    assert(snap.setup_name[0] == '\0' && snap.setup_address[0] == '\0');

    /* Disconnect -> HELD && !pending (mirrors live_check.c:114) */
    assert(xiaotai_net_disconnect() == XIAOTAI_OK);
    assert(xiaotai_net_host_wait_calls(XIAOTAI_NET_HOST_LEAVE, 1U, 3000U));
    assert(xiaotai_net_host_emit(&(xiaotai_net_driver_event_t){
               .kind = XIAOTAI_NET_DRIVER_LOST,
               .token = join1_token,
               .loss = XIAOTAI_NET_LOSS_REQUESTED,
           }) == XIAOTAI_OK);
    assert(wait_snapshot(is_held_settled, &snap));
    assert(!snap.up && !snap.ipv4 && snap.generation == 0U && snap.held && !snap.pending);

    /* Retry -> UP with strictly new generation */
    assert(xiaotai_net_host_step(XIAOTAI_NET_HOST_JOIN, &join_ok) == XIAOTAI_OK);
    assert(xiaotai_net_retry() == XIAOTAI_OK);
    assert(wait_snapshot(is_up_ipv4_settled, &snap));
    assert(snap.generation > gen1);

    /* Concurrent writer/reader consistency stress test */
    assert(xiaotai_net_host_sync(3000) == XIAOTAI_OK);
    stress_state_t stress = {0};
    pthread_t wth, readers[STRESS_READERS];
    assert(pthread_create(&wth, NULL, stress_writer_thread, &stress) == 0);
    for (size_t i = 0; i < STRESS_READERS; ++i) {
        assert(pthread_create(&readers[i], NULL, stress_reader_thread, &stress) == 0);
    }
    assert(pthread_join(wth, NULL) == 0);
    for (size_t i = 0; i < STRESS_READERS; ++i) {
        assert(pthread_join(readers[i], NULL) == 0);
    }
    assert(!atomic_load(&stress.failed));
    assert(atomic_load(&stress.ok_reads) > 0U);
    assert(atomic_load(&stress.held_readers) == STRESS_READERS);
    assert(atomic_load(&stress.up_after_held_readers) == STRESS_READERS);

    xiaotai_net_reset();
    xiaotai_framework_reset();
    xiaotai_net_host_reset();
}

static atomic_uint g_mac_events;
static uint8_t g_last_mac[6];
static atomic_uint g_reprov_done_events;
static atomic_int g_reprov_done_req_id;
static atomic_int g_reprov_done_err;
static xiaotai_signal_t g_mac_event_sig;
static xiaotai_signal_t g_reprov_done_sig;
static xiaotai_signal_t g_owner_sync_sig;

static void give_owner_sync(void *ctx)
{
    xiaotai_signal_give((xiaotai_signal_t *)ctx);
}

static void settle_live_engine(void)
{
    assert(xiaotai_run(give_owner_sync, &g_owner_sync_sig) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_owner_sync_sig, 3000U));
    assert(xiaotai_net_host_sync(3000U) == XIAOTAI_OK);
    assert(xiaotai_run(give_owner_sync, &g_owner_sync_sig) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_owner_sync_sig, 3000U));
}

static void on_live_mac_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (event && event->data && event->size == sizeof(g_last_mac)) {
        memcpy(g_last_mac, event->data, sizeof(g_last_mac));
        atomic_fetch_add(&g_mac_events, 1U);
        xiaotai_signal_give(&g_mac_event_sig);
    }
}

static void on_live_reprov_done_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event) return;
    atomic_store(&g_reprov_done_req_id, event->args.value);
    int32_t code = (int32_t)XIAOTAI_FAIL;
    if (event->data && event->size == sizeof(code)) {
        memcpy(&code, event->data, sizeof(code));
    }
    atomic_store(&g_reprov_done_err, code);
    atomic_fetch_add(&g_reprov_done_events, 1U);
    xiaotai_signal_give(&g_reprov_done_sig);
}

static xiaotai_err_t mac_observer_init(void)
{
    xiaotai_err_t err = xiaotai_event_subscribe("net.live.mac", on_live_mac_event, NULL);
    if (err != XIAOTAI_OK) return err;
    return xiaotai_event_subscribe("net.live.reprovision.done", on_live_reprov_done_event, NULL);
}

static void test_live_module_provider(void)
{
    xiaotai_net_reset();
    xiaotai_framework_reset();

    /* NULL out -> INVALID_ARG */
    assert(xiaotai_net_live_module("https://ep.example.test/services", NULL) == XIAOTAI_ERR_INVALID_ARG);

    /* Error paths MUST leave caller's *out untouched */
    xiaotai_module_t sentinel;
    memset(&sentinel, 0x5A, sizeof(sentinel));
    xiaotai_module_t out = sentinel;

    /* Invalid URLs */
    assert(xiaotai_net_live_module("ftp://ep.example.test/services", &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(memcmp(&out, &sentinel, sizeof(out)) == 0);
    assert(xiaotai_net_live_module("http://bad host/services", &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(memcmp(&out, &sentinel, sizeof(out)) == 0);
    assert(xiaotai_net_live_module("https://", &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(memcmp(&out, &sentinel, sizeof(out)) == 0);

    /* Oversized URL (>= 256 bytes) MUST fail with INVALID_SIZE, never truncate */
    char long_url[300];
    memcpy(long_url, "https://", 8U);
    memset(long_url + 8U, 'a', 260U);
    long_url[268] = '\0';
    assert(xiaotai_net_live_module(long_url, &out) == XIAOTAI_ERR_INVALID_SIZE);
    assert(memcmp(&out, &sentinel, sizeof(out)) == 0);

    /* NULL and empty URL are valid (discovery off) */
    assert(xiaotai_net_live_module(NULL, &out) == XIAOTAI_OK);
    assert(out.name != NULL && strcmp(out.name, "net") == 0);
    assert(out.needs == XIAOTAI_NEED_NETWORK);
    assert(out.init != NULL);
    assert(out.start == xiaotai_engine_net_start);
    assert(strcmp(net_live_discovery_url(), "") == 0);

    /* Stack-local URL must be copied internally (no dangling pointer after overwrite) */
    char stack_url[64];
    snprintf(stack_url, sizeof(stack_url), "https://ep.example.test/services");
    out = sentinel;
    assert(xiaotai_net_live_module(stack_url, &out) == XIAOTAI_OK);
    memset(stack_url, 'X', sizeof(stack_url) - 1U);
    assert(strcmp(net_live_discovery_url(), "https://ep.example.test/services") == 0);

    /* Verify xiaotai_net_configure was applied */
    xiaotai_net_config_t cfg = {0};
    net_config_configured(&cfg);
    assert(cfg.space != NULL && strcmp(cfg.space, "xiaotai_net") == 0);
#ifdef XIAOTAI_NET_LIVE_IMPORT_SPACE
    assert(cfg.import_space != NULL && strcmp(cfg.import_space, "early_fw") == 0);
#else
    assert(cfg.import_space != NULL && strcmp(cfg.import_space, "wifi_cfg") == 0);
#endif
    assert(cfg.dns_fallback == XIAOTAI_NET_DNS_FALLBACK_NEVER);

    /* Once framework starts with this module, repeat call returns INVALID_STATE
     * and leaves *out untouched; net.up with valid MAC emits net.live.mac. */
    atomic_store(&g_mac_events, 0U);
    memset(g_last_mac, 0, sizeof(g_last_mac));
    static const xiaotai_module_t obs_mod = {.name = "mac_obs", .init = mac_observer_init};
    const xiaotai_module_t *mods[] = {&out, &obs_mod};
    const xiaotai_framework_config_t fw = {
        .modules = mods,
        .module_count = 2U,
        .available_needs = XIAOTAI_NEED_NETWORK,
    };
    assert(xiaotai_signal_init(&g_mac_event_sig) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_reprov_done_sig) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_owner_sync_sig) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);
    xiaotai_module_t out2 = sentinel;
    assert(xiaotai_net_live_module("https://ep.example.test/services", &out2) == XIAOTAI_ERR_INVALID_STATE);
    assert(memcmp(&out2, &sentinel, sizeof(out2)) == 0);
    settle_live_engine();

    xiaotai_net_status_t fake_up = {
        .state = XIAOTAI_NET_UP,
        .generation = 7U,
        .mac_valid = true,
        .mac = {0x12U, 0x34U, 0x56U, 0x78U, 0x9AU, 0xBCU},
    };
    assert(xiaotai_event_emit(XIAOTAI_EVENT_NET_UP, NULL, &fake_up, sizeof(fake_up)) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_mac_event_sig, 3000U));
    assert(atomic_load(&g_mac_events) == 1U);
    assert(memcmp(g_last_mac, fake_up.mac, sizeof(fake_up.mac)) == 0);

    /* Local-only net.live.reprovision intent MUST be registered with XIAOTAI_INTENT_LOCAL
     * so L2 live_start triggers reprovision without handwritten extern or xiaotai/net.h.
     * Verify: external post is rejected (credentials intact), and local post actually forgets
     * saved Wi-Fi credentials and emits net.live.reprovision.done(req_id, OK) upon convergence. */
    xiaotai_net_credentials_t saved = {.ssid = "LiveReprovTest", .password = "secret-pass"};
    assert(xiaotai_net_set_credentials(&saved) == XIAOTAI_OK);
    assert(xiaotai_net_has_saved_credentials());

    atomic_store(&g_reprov_done_events, 0U);
    atomic_store(&g_reprov_done_req_id, 0);
    atomic_store(&g_reprov_done_err, (int)XIAOTAI_FAIL);
    assert(xiaotai_intent_exists("net.live.reprovision"));
    const xiaotai_args_t rep_args = {.value = 77};
    assert(xiaotai_intent_post_external("net.live.reprovision", &rep_args) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_net_has_saved_credentials());

    assert(xiaotai_intent_post("net.live.reprovision", &rep_args) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_reprov_done_sig, 3000U));
    assert(atomic_load(&g_reprov_done_events) == 1U);
    assert(atomic_load(&g_reprov_done_req_id) == 77);
    assert(atomic_load(&g_reprov_done_err) == (int)XIAOTAI_OK);
    assert(!xiaotai_net_has_saved_credentials());

    xiaotai_net_reset();
    xiaotai_framework_reset();
    xiaotai_net_host_reset();
    xiaotai_signal_deinit(&g_owner_sync_sig);
    xiaotai_signal_deinit(&g_reprov_done_sig);
    xiaotai_signal_deinit(&g_mac_event_sig);
}

int main(void)
{
    assert(strcmp(XIAOTAI_EVENT_NET_PROFILES, "net.profiles") == 0);
    test_provider_and_pre_init();
    test_bringup_fault();
    test_field_projection_and_truncation();
    test_live_module_provider();
    test_engine_lifecycle_contention_and_concurrency();
    printf("net_live_network: PASS\n");
    return 0;
}
