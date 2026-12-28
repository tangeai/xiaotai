// SPDX-License-Identifier: MIT
/* Exclusive single-link ATT server. Only the permanent BTstack task drives ATT. */
#ifdef XIAOTAI_BYLE_GATT_SDK_HEADER
#include XIAOTAI_BYLE_GATT_SDK_HEADER
#else
#include "os/os_api.h"
#include "system/timer.h"
#include "btstack/bluetooth.h"
#include "btstack/bt_profile_config.h"
/* apps/watch/log_config/lib_btstack_config.c, also checked by att_server_init. */
extern const int config_le_gatt_server_num;
#endif
#include "ble_gatt_internal.h"
#include "ble_rx_internal.h"
#include "xiaotai/port/os.h"

/* BR28 ATT records: little-endian length, flags, handle, UUID, value.
 * Keep the Build 31 handles. No vendor audio or diagnostic characteristics. */
enum { TX = 6, CCC = 7, RX = 9, DYNAMIC = 0x100, DEFAULT_PAYLOAD = 20 };
#define LE16(x) ((x) & 255), ((x) >> 8)
#define SERVICE(h, uuid) LE16(10), LE16(ATT_PROPERTY_READ), LE16(h), LE16(0x2800), LE16(uuid)
#define CHARACTERISTIC(h, flags, uuid) \
    LE16(13), LE16(ATT_PROPERTY_READ), LE16((h) - 1), LE16(0x2803), flags, LE16(h), LE16(uuid)
#define VALUE(h, flags, uuid) LE16(8), LE16(flags), LE16(h), LE16(uuid)
static const uint8_t profile[] = {
    SERVICE(1, 0x1800),
    CHARACTERISTIC(3, ATT_PROPERTY_READ, 0x2a00),
    VALUE(3, ATT_PROPERTY_READ, 0x2a00),
    SERVICE(4, 0xa039),
    CHARACTERISTIC(TX, ATT_PROPERTY_NOTIFY, 0xa042),
    VALUE(TX, ATT_PROPERTY_NOTIFY, 0xa042),
    LE16(10), LE16(DYNAMIC | ATT_PROPERTY_READ | ATT_PROPERTY_WRITE), LE16(CCC), LE16(0x2902), LE16(0),
    CHARACTERISTIC(RX, ATT_PROPERTY_WRITE, 0xa040),
    VALUE(RX, DYNAMIC | ATT_PROPERTY_WRITE, 0xa040),
    LE16(0)
};

static void *owner;
static bool fault;
struct xiaotai_ble_provision {
    byle_ble_rx_t rx;
    uint32_t generation;
    uint16_t conn, timer;
    bool subscribed, installed, sending;
};
_Static_assert(sizeof(struct xiaotai_ble_provision) == 132 && _Alignof(struct xiaotai_ble_provision) == 4, "ATT state");
static struct xiaotai_ble_provision s;

/* The SDK installs global callbacks with no unregister. Pin the task across
 * sessions. The lock also serializes the bounded RX slot with a task waiting
 * for a completed request. Never wait, read the clock or call ATT under it. */
enum access { CLAIM, TASK, CALLBACK, LINK_CALLBACK, DRAIN };
static xiaotai_err_t check_owner(enum access op)
{
    const bool irq = xiaotai_in_isr();
    uCOS_ENTER_CRITICAL();
    void *current = irq ? NULL : OSTCBCur[OS_CPU_ID];
    if (op == CLAIM && !owner) owner = current;
    const bool mine = current && owner == current;
    if ((op == CALLBACK || op == LINK_CALLBACK) && !mine) fault = true;
    if (mine && fault && op != DRAIN) byle_ble_rx_bind(&s.rx, 0);
    xiaotai_err_t rc = XIAOTAI_OK;
    if (!mine || (fault && op != DRAIN)) rc = XIAOTAI_ERR_INVALID_STATE;
    else if (op == CLAIM) rc = s.timer ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
    else if (!s.timer || (op == LINK_CALLBACK && !s.rx.peer)) rc = XIAOTAI_ERR_INVALID_STATE;
    uCOS_EXIT_CRITICAL();
    return rc;
}

static uint32_t now_ms(void) { return (uint32_t)(xiaotai_time_us() / 1000); }

static void expire(void *arg)
{
    (void)arg;
    if (check_owner(CALLBACK)) return;
    const uint32_t now = now_ms();
    uCOS_ENTER_CRITICAL();
    byle_ble_rx_expire(&s.rx, now);
    uCOS_EXIT_CRITICAL();
}

static void unbind_locked(void)
{
    byle_ble_rx_bind(&s.rx, 0);
    s.conn = 0;
    s.subscribed = false;
}

static void unbind(void)
{
    uCOS_ENTER_CRITICAL();
    unbind_locked();
    uCOS_EXIT_CRITICAL();
}

static void packet(uint8_t type, uint16_t channel, uint8_t *p, uint16_t n)
{
    (void)channel;
    if (type != HCI_EVENT_PACKET || check_owner(CALLBACK)) return;
    if (!p || n < 2 || p[1] + 2 != n) {
        unbind();
        return;
    }
    if (p[0] == HCI_EVENT_DISCONNECTION_COMPLETE) {
        if (n != 6 || (p[3] | (p[4] << 8)) == s.conn) unbind();
        return;
    }
    if (p[0] != HCI_EVENT_LE_META || n < 3) return;
    if (p[2] != HCI_SUBEVENT_LE_CONNECTION_COMPLETE &&
        p[2] != HCI_SUBEVENT_LE_ENHANCED_CONNECTION_COMPLETE) return;
    if (n != (p[2] == HCI_SUBEVENT_LE_CONNECTION_COMPLETE ? 21 : 33)) {
        unbind();
        return;
    }
    if (p[3] || p[6] != 1) return; /* successful peripheral links only */
    unbind();
    s.conn = (uint16_t)(p[4] | (p[5] << 8));
    if (s.conn > 0x0eff) return;
    if (++s.generation == 0) ++s.generation;
    uCOS_ENTER_CRITICAL();
    byle_ble_rx_bind(&s.rx, s.generation);
    uCOS_EXIT_CRITICAL();
}

static uint16_t read_att(uint16_t conn, uint16_t handle, uint16_t offset, uint8_t *data, uint16_t size)
{
    if (check_owner(LINK_CALLBACK) || conn != s.conn || handle != CCC || offset >= 2)
        return 0;
    if (!data) return 2;
    uint16_t count = 0;
    while (offset < 2 && count < size) {
        data[count++] = offset == 0 && s.subscribed;
        ++offset;
    }
    return count;
}

/* ATT Write Response acknowledges only the individual write. */
static int write_att(uint16_t conn, uint16_t handle, uint16_t mode, uint16_t offset,
                     uint8_t *data, uint16_t size)
{
    enum { DENIED = 3, UNSUPPORTED = 6, BAD_OFFSET = 7, BAD_LENGTH = 13, BUSY = 17, BAD_VALUE = 19 };
    if (check_owner(LINK_CALLBACK) || conn != s.conn) return DENIED;
    if (mode != ATT_TRANSACTION_MODE_NONE || offset) {
        if (handle == RX) {
            uCOS_ENTER_CRITICAL();
            byle_ble_rx_discard_partial(&s.rx);
            uCOS_EXIT_CRITICAL();
        }
        return offset ? BAD_OFFSET : UNSUPPORTED;
    }
    if (handle == CCC) {
        if (!data || size != 2) return BAD_LENGTH;
        if (data[1] || data[0] > 1) return BAD_VALUE;
        s.subscribed = data[0] != 0;
        return 0;
    }
    if (handle != RX) return DENIED;
    const uint32_t now = now_ms();
    uCOS_ENTER_CRITICAL();
    xiaotai_err_t rc = byle_ble_rx_feed(&s.rx, s.rx.peer, data, size, now);
    uCOS_EXIT_CRITICAL();
    if (rc == XIAOTAI_ERR_BUSY) return BUSY;
    if (rc == XIAOTAI_ERR_INVALID_SIZE) return BAD_LENGTH;
    return rc == XIAOTAI_OK ? 0 : BAD_VALUE;
}

xiaotai_err_t byle_gatt_open(void)
{
    if (!STACK_MODULES_IS_SUPPORT(BT_BTSTACK_LE) || config_le_gatt_server_num <= 0)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_err_t rc = check_owner(CLAIM);
    if (rc) return rc;
    /* Do not publish a half-installed session to callbacks or receivers. */
    const uint16_t timer = sys_timer_add(NULL, expire, 100);
    if (!timer) {
        if (!s.installed) {
            uCOS_ENTER_CRITICAL();
            owner = NULL;
            uCOS_EXIT_CRITICAL();
        }
        return XIAOTAI_ERR_NO_MEM;
    }
    if (!s.installed) {
        att_server_init(profile, read_att, write_att);
        hci_event_callback_set(packet);
        s.installed = true;
    }
    uCOS_ENTER_CRITICAL();
    if (fault) rc = XIAOTAI_ERR_INVALID_STATE;
    else s.timer = timer;
    uCOS_EXIT_CRITICAL();
    if (rc) sys_timer_del(timer);
    return rc;
}

xiaotai_err_t byle_gatt_take(xiaotai_ble_request_t *out)
{
    if (check_owner(TASK)) return XIAOTAI_ERR_INVALID_STATE;
    uCOS_ENTER_CRITICAL();
    xiaotai_err_t rc = byle_ble_rx_take(&s.rx, out);
    uCOS_EXIT_CRITICAL();
    return rc;
}

xiaotai_err_t byle_gatt_notify(uint32_t id, uint8_t *frame, uint16_t bytes)
{
    if (check_owner(TASK)) return XIAOTAI_ERR_INVALID_STATE;
    if (!frame || !bytes || bytes > DEFAULT_PAYLOAD) return XIAOTAI_ERR_INVALID_ARG;
    if (s.sending) return XIAOTAI_ERR_BUSY;
    uCOS_ENTER_CRITICAL();
    const uint32_t peer = byle_ble_rx_route(&s.rx, id);
    uCOS_EXIT_CRITICAL();
    if (!peer) return XIAOTAI_ERR_NOT_FOUND;
    if (!s.subscribed) return XIAOTAI_ERR_INVALID_STATE;
    s.sending = true;
    int rc = att_server_notify(s.conn, TX, frame, bytes);
    s.sending = false;
    if (check_owner(TASK)) return XIAOTAI_ERR_NOT_FOUND;
    /* A callback may have disconnected or replaced the peer during notify. */
    uCOS_ENTER_CRITICAL();
    xiaotai_err_t result;
    if (fault || !s.timer || byle_ble_rx_route(&s.rx, id) != peer) result = XIAOTAI_ERR_NOT_FOUND;
    else if (rc) result = XIAOTAI_FAIL; /* retain the ID for retry */
    else result = byle_ble_rx_complete(&s.rx, peer, id);
    uCOS_EXIT_CRITICAL();
    return result;
}

xiaotai_err_t byle_gatt_close(void)
{
    if (check_owner(DRAIN)) return XIAOTAI_ERR_INVALID_STATE;
    if (s.sending) return XIAOTAI_ERR_BUSY;
    uCOS_ENTER_CRITICAL();
    const uint16_t timer = s.timer;
    s.timer = 0;
    unbind_locked();
    uCOS_EXIT_CRITICAL();
    sys_timer_del(timer);
    return XIAOTAI_OK;
}

static xiaotai_err_t provision_open(xiaotai_ble_provision_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t rc = byle_gatt_open();
    if (rc == XIAOTAI_OK) *out = &s;
    return rc;
}

/* Calls on the handle are serialized by the consumer. A waiting receiver
 * may run on a worker. It owns no ATT state and borrows no callback buffer.
 * The BTstack task itself can only poll: sleeping there stalls delivery. */
static xiaotai_err_t provision_receive(xiaotai_ble_provision_t *h, xiaotai_ble_request_t *out,
                                       uint32_t ms)
{
    if (h != &s || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->struct_size < sizeof *out) return XIAOTAI_ERR_INVALID_SIZE;
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    const bool timed = ms && ms != UINT32_MAX;
    const int64_t start = timed ? xiaotai_time_us() : 0;
    for (;;) {
        uCOS_ENTER_CRITICAL();
        void *task = OSTCBCur[OS_CPU_ID];
        const bool dispatcher = task == owner;
        xiaotai_err_t rc = !task || fault || !s.timer ? XIAOTAI_ERR_INVALID_STATE
                                                       : byle_ble_rx_take(&s.rx, out);
        uCOS_EXIT_CRITICAL();
        if (rc != XIAOTAI_ERR_TIMEOUT || !ms) return rc;
        if (dispatcher) return XIAOTAI_ERR_INVALID_STATE;
        /* A final 100 Hz tick may overshoot the budget. On every wake,
         * observe a complete request or terminal state before timing out. */
        if (timed && xiaotai_time_us() - start >= (int64_t)ms * 1000)
            return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
    }
}

static xiaotai_err_t provision_reply(xiaotai_ble_provision_t *h, uint32_t id, uint32_t result,
                                     uint32_t ms)
{
    (void)ms; /* One immediate submission. Never sleep or auto-retry on BTstack. */
    if (h != &s || (result != XIAOTAI_BLE_PROVISION_ACCEPTED &&
                    result != XIAOTAI_BLE_PROVISION_REJECTED)) return XIAOTAI_ERR_INVALID_ARG;
    /* Build 31 B003 is a final result, sent only at the caller's request. */
    uint8_t frame[] = {0xaa, 0x55, 3, 0xb0, 3, result == XIAOTAI_BLE_PROVISION_ACCEPTED ? 1 : 2, 0};
    frame[6] = (uint8_t)(0U - (frame[2] + frame[3] + frame[4] + frame[5]));
    return byle_gatt_notify(id, frame, sizeof frame);
}

static xiaotai_err_t provision_close(xiaotai_ble_provision_t *h, uint32_t ms)
{
    (void)ms; /* Synchronous teardown on the same owner, BUSY if sending. */
    return h == &s ? byle_gatt_close() : XIAOTAI_ERR_INVALID_ARG;
}

const xiaotai_chip_cap_t *byle_ble_provision_cap(void)
{
    static const xiaotai_ble_provision_ops_t ops = {
        .open = provision_open, .receive = provision_receive,
        .reply = provision_reply, .close = provision_close,
    };
    static const xiaotai_chip_cap_t cap = {
        .struct_size = sizeof cap, .id = XIAOTAI_CHIP_BLE_PROVISION,
        .major = XIAOTAI_BLE_PROVISION_API_VERSION_MAJOR,
        .minor = XIAOTAI_BLE_PROVISION_API_VERSION_MINOR,
        .patch = XIAOTAI_BLE_PROVISION_API_VERSION_PATCH,
        .limit = 1, .ops_size = sizeof ops, .ops = &ops,
    };
    return STACK_MODULES_IS_SUPPORT(BT_BTSTACK_LE) && config_le_gatt_server_num > 0 ? &cap : NULL;
}
