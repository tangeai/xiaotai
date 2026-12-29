// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_hw_ctrl.h"
#include "xiaotai/cloud_hw_ctrl.h"

#ifdef XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX
#error "The hardware control contract must not pull in cloud_service.h"
#endif
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include <assert.h>
#include <string.h>

typedef xiaotai_hw_ctrl_cmd_t Command;
typedef xiaotai_hw_ctrl_ack_t Ack;
typedef xiaotai_cloud_service_session Session;
typedef bool (*Handler)(void *, const Command *);

#ifdef __cplusplus
#include <type_traits>
#define CHECK static_assert
#define CHECK_TYPE(expr, type) static_assert(std::is_same_v<decltype(expr), type>, #expr)
#define EMPTY {}
// Require C linkage as well as compatible session and callback types.
extern "C" {
xiaotai_err_t xiaotai_cloud_hw_ctrl_decode(const char *, size_t, uint64_t, Command *);
xiaotai_err_t xiaotai_cloud_hw_ctrl_encode_ack(const Ack *, char *, size_t, size_t *);
xiaotai_err_t xiaotai_cloud_service_set_hw_ctrl_handler(Session *, Handler, void *);
xiaotai_err_t xiaotai_cloud_service_send_hw_ctrl_ack(Session *, const Ack *);
}
#else
#define CHECK _Static_assert
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#define EMPTY {0}
#endif

CHECK_TYPE(&xiaotai_cloud_hw_ctrl_decode, xiaotai_err_t (*)(const char *, size_t, uint64_t, Command *));
CHECK_TYPE(&xiaotai_cloud_hw_ctrl_encode_ack, xiaotai_err_t (*)(const Ack *, char *, size_t, size_t *));
CHECK_TYPE((xiaotai_cloud_hw_ctrl_handler_fn_t)0, Handler);
CHECK_TYPE(&xiaotai_cloud_service_set_hw_ctrl_handler, xiaotai_err_t (*)(Session *, Handler, void *));
CHECK_TYPE(&xiaotai_cloud_service_send_hw_ctrl_ack, xiaotai_err_t (*)(Session *, const Ack *));

CHECK(XIAOTAI_HW_CTRL_CMD_ID == 98308U && XIAOTAI_HW_CTRL_ACK_ID == 98309U, "P2P command IDs");
CHECK(XIAOTAI_HW_CTRL_ACK_JSON_MAX == 4096U, "maximum encoded bytes");
CHECK(XIAOTAI_HW_CTRL_FIELD_CHARS_MAX == 32U && XIAOTAI_HW_CTRL_MESSAGE_CHARS_MAX == 160U,
      "Unicode scalar limits");
CHECK(XIAOTAI_HW_CTRL_SLOT_UNKNOWN == 0 && XIAOTAI_HW_CTRL_ACTION_UNKNOWN == 0, "inert defaults");
#define SLOT(name, n) CHECK(XIAOTAI_HW_CTRL_SLOT_##name == n, #name)
SLOT(DPAD_UP, 1);
SLOT(DPAD_RIGHT, 2);
SLOT(DPAD_DOWN, 3);
SLOT(DPAD_LEFT, 4);
SLOT(CENTER, 5);
SLOT(K1, 6);
SLOT(K2, 7);
SLOT(K3, 8);
SLOT(K4, 9);
SLOT(K5, 10);
SLOT(K6, 11);
SLOT(K7, 12);
CHECK(XIAOTAI_HW_CTRL_ACTION_CLICK == 1 && XIAOTAI_HW_CTRL_ACTION_HOLD_START == 2 &&
      XIAOTAI_HW_CTRL_ACTION_HOLD_PING == 3 && XIAOTAI_HW_CTRL_ACTION_HOLD_STOP == 4, "actions");

CHECK_TYPE(((Command *)0)->generation, uint64_t);
CHECK_TYPE(((Command *)0)->slot, xiaotai_hw_ctrl_slot_t);
CHECK_TYPE(((Command *)0)->action, xiaotai_hw_ctrl_action_t);
CHECK_TYPE(((Command *)0)->seq, uint64_t);
CHECK_TYPE(((Command *)0)->ts_ms, uint64_t);
CHECK_TYPE(((Ack *)0)->generation, uint64_t);
CHECK_TYPE(((Ack *)0)->active, bool);
CHECK_TYPE(((Ack *)0)->ok, bool);
#define BUFFER(type, name, n) CHECK_TYPE(&((type *)0)->name, char (*)[n])
BUFFER(Command, control, 16);
BUFFER(Command, field, 129);
BUFFER(Command, value, 65);
BUFFER(Command, req_id, 65);
BUFFER(Ack, control, 16);
BUFFER(Ack, req_id, 65);
BUFFER(Ack, message, 641);
/* A JSON control character takes at most six bytes. Other UTF-8 scalars need at most four. */
#define ACK_BASE "{\"control\":\"\",\"req_id\":\"\",\"active\":false,\"ok\":false,\"message\":\"\"}"
#define ACK_BOUND (sizeof(ACK_BASE) - 1U + XIAOTAI_HW_CTRL_CONTROL_CAP - 1U + \
                   6U * (XIAOTAI_HW_CTRL_REQ_ID_CAP - 1U + XIAOTAI_HW_CTRL_MESSAGE_CHARS_MAX))
CHECK(ACK_BOUND <= XIAOTAI_HW_CTRL_ACK_JSON_MAX && ACK_BOUND <= XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX,
      "a compact reply fits one RTC command even after escaping");
CHECK(sizeof(Command) == XIAOTAI_EVENT_SIZE_RTC_HW_CTRL && sizeof(Command) <= XIAOTAI_EVENT_DATA_MAX,
      "catalog must describe the complete command");

int main(void)
{
    const Command cmd = EMPTY;
    const Ack ack = EMPTY;
    assert(!cmd.generation && cmd.slot == XIAOTAI_HW_CTRL_SLOT_UNKNOWN &&
           cmd.action == XIAOTAI_HW_CTRL_ACTION_UNKNOWN && !cmd.control[0] && !cmd.field[0] &&
           !cmd.value[0] && !cmd.req_id[0] && !cmd.seq && !cmd.ts_ms);
    assert(!ack.generation && !ack.control[0] && !ack.req_id[0] && !ack.active && !ack.ok && !ack.message[0]);

    xiaotai_event_t event = EMPTY;
    event.name = XIAOTAI_EVENT_CLOUD_SERVICE_RTC_HW_CTRL;
    assert(strcmp(event.name, "cloud.service.rtc.hw_ctrl") == 0);
    const xiaotai_event_meta_t meta = xiaotai_event_meta(&event);
    assert(meta.id == 61 && meta.payload_type == XIAOTAI_EVENT_PAYLOAD_RTC_HW_CTRL &&
           meta.payload_type == 24 && meta.payload_ver == 1 && meta.payload_size == sizeof cmd);
    return 0;
}
