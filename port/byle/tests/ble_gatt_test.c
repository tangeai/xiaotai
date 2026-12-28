// SPDX-License-Identifier: MIT
#include "mock_gatt.h"
#include "ble_gatt_internal.h"
#include "xiaotai/port/os.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed at line %d\n", __LINE__); abort(); } } while (0)

int modules, config_le_gatt_server_num;
static int owner, other, locked, installs, sends, tx_result;
static bool irq, refuse, drop;
static int64_t now;
static uint16_t expected;
static btstack_packet_handler_t event;
static att_write_callback_t write_att;
static att_read_callback_t read_att;
static void (*expire)(void *);
void *OSTCBCur[1] = {&owner};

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
void sys_timer_del(uint16_t id) { CHECK(!locked && expire && id == 19); expire = NULL; }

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

void hci_event_callback_set(btstack_packet_handler_t cb) { CHECK(!locked && !event && cb); event = cb; }

static uint8_t frame[] = {0xaa, 0x55, 5, 0x30, 1, 1, 'A', 0, 0x88};
static uint8_t ccc[] = {1, 0}, payload[] = {0x17, 0x22}; /* opaque test bytes */
static xiaotai_ble_request_t out = {.struct_size = sizeof out};
static void disconnect_peer(uint8_t handle);
int att_server_notify(uint16_t conn, uint16_t handle, uint8_t *p, uint16_t bytes)
{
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

int main(void)
{
    modules = 2; /* advertising only */
    config_le_gatt_server_num = 1;
    CHECK(byle_gatt_open() == XIAOTAI_ERR_NOT_SUPPORTED && !expire && !installs);
    modules = BT_BTSTACK_LE;
    config_le_gatt_server_num = 0;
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
    OSTCBCur[0] = &other;
    CHECK(byle_gatt_close() != XIAOTAI_OK && byle_gatt_take(&out) != XIAOTAI_OK);
    OSTCBCur[0] = &owner;
    CHECK(!WRITE(9, frame, 3) && !byle_gatt_close() && !expire);
    CHECK(WRITE(9, frame, 9));
    CHECK(!byle_gatt_open() && installs == 1 && WRITE(9, frame, 9));
    connect_peer(5, 1);
    CHECK(WRITE(9, frame + 3, 6));
    CHECK(!WRITE(7, ccc, 2) && !WRITE(9, frame, 9) && !byle_gatt_take(&out));
    drop = true;
    CHECK(byle_gatt_notify(out.request_id, payload, 2) == XIAOTAI_ERR_NOT_FOUND);
    drop = false;
    connect_peer(5, 1);
    CHECK(!WRITE(7, ccc, 2) && !WRITE(9, frame, 9) && !byle_gatt_take(&out));
    OSTCBCur[0] = &other;
    disconnect_peer(5); /* Callback on an unexpected task invalidates routing. */
    OSTCBCur[0] = &owner;
    CHECK(byle_gatt_notify(out.request_id, payload, 2) == XIAOTAI_ERR_INVALID_STATE && sends == 3);
    CHECK(!byle_gatt_close() && !expire && !locked);
    CHECK(byle_gatt_open() == XIAOTAI_ERR_INVALID_STATE && installs == 1);
    return 0;
}
