// SPDX-License-Identifier: MIT
#include "mock_gatt.h"
#include "mock_gpio.h"
#include "byle_gpio.h"
#include "chip_suite.h"
#include "ble_gatt_internal.h"
#include "xiaotai/port/os.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed at line %d\n", __LINE__); abort(); } } while (0)

struct mock_port_b mock_b;
void spin_lock(unsigned *p) { (void)p; abort(); }
void spin_unlock(unsigned *p) { (void)p; abort(); }
int gpio_read(uint32_t pin) { (void)pin; abort(); }
int gpio_set_die(uint32_t pin, int x) { (void)pin; (void)x; abort(); }
int gpio_set_direction(uint32_t pin, uint32_t x) { (void)pin; (void)x; abort(); }
int gpio_set_pull_down(uint32_t pin, int x) { (void)pin; (void)x; abort(); }
int gpio_set_pull_up(uint32_t pin, int x) { (void)pin; (void)x; abort(); }

int modules, config_le_gatt_server_num;
static int owner, other, locked, installs, sends, tx_result;
static bool irq, refuse, drop, probe_registration, fail_registration;
static int64_t now;
static uint16_t expected;
static btstack_packet_handler_t event;
static att_write_callback_t write_att;
static att_read_callback_t read_att;
static void (*expire)(void *);
void *OSTCBCur[2] = {NULL, &owner};

void uCOS_ENTER_CRITICAL(void) { CHECK(!locked); locked = 1; }
void uCOS_EXIT_CRITICAL(void) { CHECK(locked); locked = 0; }
bool xiaotai_in_isr(void) { return irq; }
int64_t xiaotai_time_us(void) { CHECK(!locked); return now; }

uint16_t sys_timer_add(void *arg, void (*cb)(void *), uint32_t ms)
{
    CHECK(!locked && !arg && cb && !expire && ms && ms <= 100);
    if (refuse) return 0;
    expire = cb;
    return 19;
}
void sys_timer_del(uint16_t id)
{
    CHECK(!locked && expire && id == 19);
    xiaotai_ble_request_t r = {.struct_size = sizeof r};
    CHECK(byle_gatt_take(&r) == XIAOTAI_ERR_INVALID_STATE);
    expire = NULL;
}

void att_server_init(const uint8_t *p, att_read_callback_t read_cb, att_write_callback_t write_cb)
{
    CHECK(!locked && !installs++ && read_cb && write_cb && expire);
    for (unsigned h = 1; h <= 9; ++h, p += p[0]) {
        CHECK(!p[1] && p[0] >= 8 && p[4] == h && !p[5]);
        if (h == 4) CHECK(p[0] == 10 && p[8] == 0x39 && p[9] == 0xa0);
        if (h == 6) CHECK(p[2] == 16 && p[6] == 0x42 && p[7] == 0xa0);
        if (h == 7) CHECK(p[2] == 10 && p[3] == 1 && p[6] == 2 && p[7] == 0x29);
        if (h == 9) CHECK(p[2] == 8 && p[3] == 1 && p[6] == 0x40 && p[7] == 0xa0);
    }
    CHECK(!p[0] && !p[1]);
    read_att = read_cb;
    write_att = write_cb;
}

void hci_event_callback_set(btstack_packet_handler_t cb)
{
    CHECK(!locked && !event && cb);
    if (probe_registration) {
        xiaotai_ble_request_t r = {.struct_size = sizeof r};
        CHECK(byle_gatt_take(&r) == XIAOTAI_ERR_INVALID_STATE);
    }
    event = cb;
    if (fail_registration) {
        OSTCBCur[OS_CPU_ID] = &other;
        expire(NULL); /* a callback on the wrong task before publication */
        OSTCBCur[OS_CPU_ID] = &owner;
    }
}

static uint8_t frame[] = {0xaa, 0x55, 5, 0x30, 1, 1, 'A', 0, 0x88};
static uint8_t ccc[] = {1, 0}, payload[] = {0x17, 0x22}; /* opaque test bytes */
static xiaotai_ble_request_t out = {.struct_size = sizeof out};
static void disconnect_peer(uint8_t handle);
static const xiaotai_ble_provision_ops_t *ops;
static xiaotai_ble_provision_t *session;
static const uint8_t *result_frame;
static const uint8_t accepted[] = {0xaa, 0x55, 3, 0xb0, 3, 1, 0x49};
static const uint8_t rejected[] = {0xaa, 0x55, 3, 0xb0, 3, 2, 0x48};
static unsigned attempts, waits;
static enum { NONE, FRAME, CLOSE, FAULT } inject;
static unsigned inject_at;
int att_server_notify(uint16_t conn, uint16_t handle, uint8_t *p, uint16_t bytes)
{
    if (result_frame) {
        CHECK(!locked && conn == expected && handle == 6 && bytes == 7 && !memcmp(p, result_frame, 7));
        CHECK(ops->close(session, 0) == XIAOTAI_ERR_BUSY);
        if (drop) disconnect_peer((uint8_t)conn);
        ++attempts;
        return tx_result;
    }
    CHECK(!locked && conn == expected && handle == 6 && bytes == 2 && !memcmp(p, payload, 2));
    CHECK(byle_gatt_notify(out.request_id, payload, 2) == XIAOTAI_ERR_BUSY);
    CHECK(byle_gatt_close() == XIAOTAI_ERR_BUSY);
    if (drop) disconnect_peer((uint8_t)conn);
    ++sends;
    return tx_result;
}

static void connect_peer(uint8_t handle, uint8_t kind)
{
    uint8_t p[33] = {0x3e, kind == 1 ? 19 : 31, kind, 0, handle, 0, 1};
    event(4, 0, p, p[1] + 2);
    expected = handle;
}
static void disconnect_peer(uint8_t handle)
{
    uint8_t p[] = {5, 4, 0, handle, 0, 0x13};
    event(4, 0, p, sizeof p);
}
#define WRITE(h, p, n) write_att(expected, (h), 0, 0, (p), (n))

/* Simulate the BTstack task progressing while a receiver is asleep. */
void xiaotai_delay_ms(uint32_t ms)
{
    CHECK(!locked && OSTCBCur[OS_CPU_ID] == &other && ms == 1);
    ++waits;
    CHECK(waits <= 8); /* an unobserved fault must fail even for infinite waits */
    if (waits == inject_at) {
        if (inject == FAULT) {
            disconnect_peer(7); /* callback on the wrong task */
        } else {
            OSTCBCur[OS_CPU_ID] = &owner;
            if (inject == CLOSE) CHECK(!ops->close(session, 0));
            else CHECK(inject == FRAME && !WRITE(9, frame, sizeof frame));
            OSTCBCur[OS_CPU_ID] = &other;
        }
        inject = NONE;
    }
    now += 10000; /* 100 Hz: event before the tick, receiver resumes after it */
}

static void provision(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_BLE_PROVISION);
    CHECK(cap && !chip_check_cap(cap, XIAOTAI_CHIP_BLE_PROVISION, 0));
    CHECK(cap->limit == 1 && !cap->features && cap->ops_size == sizeof *ops);
    ops = cap->ops;
    CHECK(ops->open(NULL) == XIAOTAI_ERR_INVALID_ARG);
    refuse = true;
    CHECK(ops->open(&session) == XIAOTAI_ERR_NO_MEM && !session && !expire);
    refuse = false;
    CHECK(!ops->open(&session) && session && expire && installs == 1);
    xiaotai_ble_provision_t *second = NULL;
    CHECK(ops->open(&second) == XIAOTAI_ERR_BUSY && !second);
    CHECK(ops->close(NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(ops->receive(NULL, &out, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(ops->receive(session, NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(ops->reply(NULL, 1, 1, 0) == XIAOTAI_ERR_INVALID_ARG);

    struct { xiaotai_ble_request_t req; uint32_t tail; } ext = {
        .req = {.struct_size = sizeof ext, .request_id = 7}, .tail = 42,
    };
    xiaotai_ble_request_t *r = &ext.req;
    connect_peer(7, 1);
    CHECK(!WRITE(7, ccc, 2));
    CHECK(ops->receive(session, r, 0) == XIAOTAI_ERR_TIMEOUT && !waits);
    CHECK(ops->receive(session, r, UINT32_MAX) == XIAOTAI_ERR_INVALID_STATE);
    irq = true;
    CHECK(ops->receive(session, r, 0) == XIAOTAI_ERR_INVALID_STATE);
    irq = false;
    OSTCBCur[OS_CPU_ID] = &other;
    const xiaotai_ble_request_t before = *r;
    CHECK(ops->receive(session, r, 11) == XIAOTAI_ERR_TIMEOUT && waits == 2);
    CHECK(!memcmp(r, &before, sizeof before) && !attempts);
    inject = FRAME;
    inject_at = 3;
    CHECK(ops->receive(session, r, 1) == XIAOTAI_OK && waits == 3);
    CHECK(r->request_id && r->ssid_bytes == 1 && r->ssid[0] == 'A' && !r->password_bytes);
    CHECK(ops->receive(session, r, 0) == XIAOTAI_ERR_BUSY && !attempts);
    CHECK(r->struct_size == sizeof ext && ext.tail == 42);
    const uint32_t old = r->request_id;
    CHECK(ops->reply(session, old, 1, 0) == XIAOTAI_ERR_INVALID_STATE);
    OSTCBCur[OS_CPU_ID] = &owner;
    disconnect_peer(7);
    CHECK(ops->reply(session, old, 1, 0) == XIAOTAI_ERR_NOT_FOUND);
    connect_peer(7, 10);
    uint8_t example[] = {0xaa, 0x55, 6, 0x30, 1, 1, 'A', 1, 'B', 0x44};
    CHECK(!WRITE(9, example, 3) && !WRITE(9, example + 3, 7) && !attempts);
    memset(example, 0, sizeof example);
    r->struct_size = sizeof *r - 1;
    CHECK(ops->receive(session, r, 0) == XIAOTAI_ERR_INVALID_SIZE && r->request_id == old);
    r->struct_size = sizeof ext;
    CHECK(!ops->receive(session, r, UINT32_MAX) && r->request_id != old && waits == 3);
    CHECK(r->password_bytes == 1 && r->password[0] == 'B' && r->ssid[0] == 'A');
    uint32_t id = r->request_id;
    memset(r, 0, sizeof *r);
    r->struct_size = sizeof ext;
    r->request_id = id;
    CHECK(ops->reply(session, old, 1, 0) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(ops->reply(session, id, 2, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(ops->reply(session, id, 1, 0) == XIAOTAI_ERR_INVALID_STATE && !attempts);
    CHECK(!WRITE(7, ccc, 2));
    result_frame = accepted;
    tx_result = 87;
    CHECK(ops->reply(session, id, XIAOTAI_BLE_PROVISION_ACCEPTED, 0) == XIAOTAI_FAIL && attempts == 1);
    CHECK(ops->receive(session, r, 0) == XIAOTAI_ERR_BUSY && r->request_id == id);
    tx_result = 0;
    CHECK(!ops->reply(session, id, XIAOTAI_BLE_PROVISION_ACCEPTED, 100) && attempts == 2);
    CHECK(ops->reply(session, id, 1, 0) == XIAOTAI_ERR_NOT_FOUND && attempts == 2);
    OSTCBCur[OS_CPU_ID] = &other;
    inject = FRAME;
    inject_at = 4;
    CHECK(!ops->receive(session, r, UINT32_MAX) && waits == 4);
    CHECK(!r->password_bytes && !r->password[0] && r->request_id != id);
    OSTCBCur[OS_CPU_ID] = &owner;
    result_frame = rejected;
    CHECK(!ops->reply(session, r->request_id, XIAOTAI_BLE_PROVISION_REJECTED, 0) && attempts == 3);
    CHECK(!WRITE(9, frame, 9) && !ops->receive(session, r, 0));
    drop = true;
    CHECK(ops->reply(session, r->request_id, 0, 0) == XIAOTAI_ERR_NOT_FOUND && attempts == 4);
    drop = false;
    CHECK(!ops->close(session, 0) && !expire);
    CHECK(ops->receive(session, r, 0) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(ops->reply(session, r->request_id, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(ops->close(session, 0) == XIAOTAI_ERR_INVALID_STATE && attempts == 4);
    CHECK(!ops->open(&session));
    connect_peer(7, 1);
    CHECK(!WRITE(7, ccc, 2) && !WRITE(9, frame, 9) && !ops->receive(session, r, 0));
    id = r->request_id;
    CHECK(!ops->close(session, 0) && !ops->open(&session));
    connect_peer(7, 1);
    CHECK(!WRITE(7, ccc, 2) && !WRITE(9, frame, 9) && !ops->receive(session, r, 0));
    CHECK(ops->reply(session, id, 0, 0) == XIAOTAI_ERR_NOT_FOUND && attempts == 4);
    CHECK(!ops->reply(session, r->request_id, 0, 0) && attempts == 5);
    CHECK(!ops->close(session, UINT32_MAX) && !expire && !locked);
    memset(r, 0, sizeof *r);
    result_frame = NULL;
}

/* Each fault case needs a fresh process: a lost callback permanently
 * invalidates the installed transport. Never reset it from the test. */
static void wait_case(const char *name)
{
    modules = BT_BTSTACK_LE;
    config_le_gatt_server_num = 1;
    probe_registration = !strcmp(name, "publish");
    fail_registration = !strcmp(name, "install-fault");
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_BLE_PROVISION);
    CHECK(cap && cap->ops);
    ops = cap->ops;
    if (fail_registration) {
        CHECK(ops->open(&session) == XIAOTAI_ERR_INVALID_STATE && !session && !expire);
        CHECK(ops->open(&session) == XIAOTAI_ERR_INVALID_STATE && installs == 1 && !locked);
        return;
    }
    CHECK(!ops->open(&session));
    connect_peer(7, 1);
    inject_at = 2;
    uint32_t ms = 11;
    if (probe_registration) inject = FRAME;
    else if (!strcmp(name, "close")) inject = CLOSE;
    else {
        inject = FAULT;
        if (!strcmp(name, "forever")) ms = UINT32_MAX;
        else CHECK(!strcmp(name, "fault"));
    }
    OSTCBCur[OS_CPU_ID] = &other;
    const xiaotai_ble_request_t before = out;
    xiaotai_err_t rc = ops->receive(session, &out, ms);
    CHECK(waits == 2 && inject == NONE && !attempts && !sends);
    if (probe_registration) {
        CHECK(rc == XIAOTAI_OK && out.request_id && out.ssid_bytes == 1 && out.ssid[0] == 'A');
    } else {
        CHECK(rc == XIAOTAI_ERR_INVALID_STATE && !memcmp(&out, &before, sizeof out));
    }
    OSTCBCur[OS_CPU_ID] = &owner;
    if (expire) CHECK(!ops->close(session, 0));
    CHECK(!expire && !locked);
    memset(&out, 0, sizeof out);
}

int main(int argc, char **argv)
{
    if (argc == 2) {
        wait_case(argv[1]);
        return 0;
    }
    modules = 2; /* advertising only */
    config_le_gatt_server_num = 1;
    CHECK(!xiaotai_chip_query(XIAOTAI_CHIP_BLE_PROVISION));
    CHECK(byle_gatt_open() == XIAOTAI_ERR_NOT_SUPPORTED && !expire && !installs);
    modules = BT_BTSTACK_LE;
    config_le_gatt_server_num = 0;
    CHECK(!xiaotai_chip_query(XIAOTAI_CHIP_BLE_PROVISION));
    CHECK(byle_gatt_open() == XIAOTAI_ERR_NOT_SUPPORTED && !expire && !installs);
    config_le_gatt_server_num = 1;
    irq = true;
    CHECK(byle_gatt_open() == XIAOTAI_ERR_INVALID_STATE);
    irq = false;
    refuse = true;
    CHECK(byle_gatt_open() == XIAOTAI_ERR_NO_MEM && !event && !installs && !expire);
    refuse = false;
    CHECK(!byle_gatt_open() && event && write_att && read_att && expire);
    CHECK(byle_gatt_open() == XIAOTAI_ERR_BUSY);
    CHECK(WRITE(9, frame, sizeof frame));
    uint8_t bad[8] = {0x3e, 6, 1, 0, 3, 0, 1};
    event(4, 0, bad, sizeof bad);
    CHECK(write_att(3, 9, 0, 0, frame, sizeof frame));
    connect_peer(3, 1);
    CHECK(write_att(4, 9, 0, 0, frame, 2) && WRITE(10, frame, 2));
    CHECK(!WRITE(9, frame, 2) && write_att(3, 9, 1, 0, frame, 2));
    CHECK(WRITE(9, frame + 2, 7));
    CHECK(!WRITE(9, frame, 2) && write_att(3, 9, 0, 1, frame, 2));
    CHECK(WRITE(9, frame + 2, 7));
    CHECK(!WRITE(9, frame, 2));
    now = 2000000;
    expire(NULL);
    now += (INT64_C(1) << 32) * 1000 - 1999000; /* an expired prefix cannot reappear */
    CHECK(WRITE(9, frame + 2, 7));
    CHECK(byle_gatt_take(&out) == XIAOTAI_ERR_TIMEOUT && !out.request_id);
    frame[8] ^= 1;
    CHECK(WRITE(9, frame, sizeof frame));
    CHECK(byle_gatt_take(&out) == XIAOTAI_ERR_TIMEOUT && !out.request_id && !sends);
    frame[8] ^= 1;
    CHECK(!WRITE(9, frame, 2) && !WRITE(9, frame + 2, 7));
    CHECK(byle_gatt_take(NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(!byle_gatt_take(&out) && out.ssid[0] == 'A');
    uint32_t stale = out.request_id;
    CHECK(byle_gatt_notify(stale, payload, 2) != XIAOTAI_OK && !sends);
    CHECK(WRITE(7, NULL, 2) && WRITE(7, ccc, 1) && WRITE(7, frame, 2));
    CHECK(!WRITE(7, ccc, 2));
    uint8_t cfg[2] = {9, 9};
    CHECK(read_att(3, 7, 0, NULL, 0) == 2 && read_att(3, 7, 0, cfg, 2) == 2);
    CHECK(!memcmp(ccc, cfg, 2) && !read_att(4, 7, 0, cfg, 2));
    connect_peer(4, 10); /* switch directly, no disconnect */
    disconnect_peer(3);
    CHECK(!WRITE(9, frame, 9) && !byle_gatt_take(&out) && out.request_id != stale);
    CHECK(byle_gatt_notify(stale, payload, 2) == XIAOTAI_ERR_NOT_FOUND && !sends);
    CHECK(byle_gatt_notify(out.request_id, payload, 2) != XIAOTAI_OK && !sends);
    CHECK(!WRITE(7, ccc, 2));
    CHECK(byle_gatt_notify(out.request_id, payload, 21) != XIAOTAI_OK && !sends);
    uint8_t off[2] = {0};
    CHECK(!WRITE(7, off, 2));
    CHECK(byle_gatt_notify(out.request_id, payload, 2) == XIAOTAI_ERR_INVALID_STATE && !sends);
    CHECK(!WRITE(7, ccc, 2));
    tx_result = 87;
    CHECK(byle_gatt_notify(out.request_id, payload, 2) != XIAOTAI_OK && sends == 1);
    CHECK(byle_gatt_take(&out) == XIAOTAI_ERR_BUSY);
    tx_result = 0;
    CHECK(!byle_gatt_notify(out.request_id, payload, 2) && sends == 2);
    CHECK(byle_gatt_notify(out.request_id, payload, 2) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(!WRITE(9, frame, 9) && !byle_gatt_take(&out));
    disconnect_peer(4);
    connect_peer(4, 1); /* reused ATT handle */
    CHECK(!WRITE(7, ccc, 2));
    CHECK(byle_gatt_notify(out.request_id, payload, 2) == XIAOTAI_ERR_NOT_FOUND);
    OSTCBCur[OS_CPU_ID] = &other;
    CHECK(byle_gatt_close() != XIAOTAI_OK && byle_gatt_take(&out) != XIAOTAI_OK);
    OSTCBCur[OS_CPU_ID] = &owner;
    CHECK(!WRITE(9, frame, 3) && !byle_gatt_close() && !expire);
    CHECK(WRITE(9, frame, 9));
    CHECK(!byle_gatt_open() && installs == 1 && WRITE(9, frame, 9));
    connect_peer(5, 1);
    CHECK(WRITE(9, frame + 3, 6));
    CHECK(!WRITE(7, ccc, 2) && !WRITE(9, frame, 9) && !byle_gatt_take(&out));
    drop = true;
    CHECK(byle_gatt_notify(out.request_id, payload, 2) == XIAOTAI_ERR_NOT_FOUND);
    drop = false;
    CHECK(!byle_gatt_close());
    provision();
    CHECK(!byle_gatt_open());
    connect_peer(5, 1);
    CHECK(!WRITE(7, ccc, 2) && !WRITE(9, frame, 9) && !byle_gatt_take(&out));
    OSTCBCur[OS_CPU_ID] = &other;
    disconnect_peer(5); /* Callback on an unexpected task invalidates routing. */
    OSTCBCur[OS_CPU_ID] = &owner;
    CHECK(byle_gatt_notify(out.request_id, payload, 2) == XIAOTAI_ERR_INVALID_STATE && sends == 3);
    CHECK(!byle_gatt_close() && !expire && !locked);
    CHECK(byle_gatt_open() == XIAOTAI_ERR_INVALID_STATE && installs == 1);
    return 0;
}
