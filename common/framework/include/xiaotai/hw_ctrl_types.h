// SPDX-License-Identifier: MIT
#pragma once
/* Shared event and result values only. No transport IDs, session or I/O. */
#include <stdbool.h>
#include <stdint.h>

/* 字符按 Unicode 标量计。下列 CAP 为 UTF-8 数组容量，含末尾 NUL。
 * 拒绝嵌入 NUL、非法 UTF-8 及超限内容，不截断。 */
#define XIAOTAI_HW_CTRL_FIELD_CHARS_MAX 32U
#define XIAOTAI_HW_CTRL_MESSAGE_CHARS_MAX 160U
#define XIAOTAI_HW_CTRL_CONTROL_CAP 16U
#define XIAOTAI_HW_CTRL_FIELD_CAP (4U * XIAOTAI_HW_CTRL_FIELD_CHARS_MAX + 1U)
#define XIAOTAI_HW_CTRL_VALUE_CAP 65U
#define XIAOTAI_HW_CTRL_REQ_ID_CAP 65U
#define XIAOTAI_HW_CTRL_MESSAGE_CAP (4U * XIAOTAI_HW_CTRL_MESSAGE_CHARS_MAX + 1U)

typedef enum {
    XIAOTAI_HW_CTRL_SLOT_UNKNOWN = 0,
    XIAOTAI_HW_CTRL_SLOT_DPAD_UP,
    XIAOTAI_HW_CTRL_SLOT_DPAD_RIGHT,
    XIAOTAI_HW_CTRL_SLOT_DPAD_DOWN,
    XIAOTAI_HW_CTRL_SLOT_DPAD_LEFT,
    XIAOTAI_HW_CTRL_SLOT_CENTER,
    XIAOTAI_HW_CTRL_SLOT_K1,
    XIAOTAI_HW_CTRL_SLOT_K2,
    XIAOTAI_HW_CTRL_SLOT_K3,
    XIAOTAI_HW_CTRL_SLOT_K4,
    XIAOTAI_HW_CTRL_SLOT_K5,
    XIAOTAI_HW_CTRL_SLOT_K6,
    XIAOTAI_HW_CTRL_SLOT_K7
} xiaotai_hw_ctrl_slot_t;

typedef enum {
    XIAOTAI_HW_CTRL_ACTION_UNKNOWN = 0,
    XIAOTAI_HW_CTRL_ACTION_CLICK,
    XIAOTAI_HW_CTRL_ACTION_HOLD_START,
    XIAOTAI_HW_CTRL_ACTION_HOLD_PING,
    XIAOTAI_HW_CTRL_ACTION_HOLD_STOP
} xiaotai_hw_ctrl_action_t;

/* 两种结构均从全零初始化，零代次无效，UNKNOWN 不投递。 */
typedef struct {
    uint64_t generation; /* 本地连接代次，不上行 */
    xiaotai_hw_ctrl_slot_t slot;
    xiaotai_hw_ctrl_action_t action;
    char control[XIAOTAI_HW_CTRL_CONTROL_CAP]; /* 与 slot 对应的小写槽位名 */
    char field[XIAOTAI_HW_CTRL_FIELD_CAP];     /* 1 至 32 字符 */
    char value[XIAOTAI_HW_CTRL_VALUE_CAP];     /* hold_stop 由发送端填入停止值，默认 "stop" */
    char req_id[XIAOTAI_HW_CTRL_REQ_ID_CAP];
    uint64_t seq;   /* 客户端递增序号 */
    uint64_t ts_ms; /* ts，客户端 Unix 毫秒 */
} xiaotai_hw_ctrl_cmd_t;

/* generation、control、req_id 均复制自同一条命令。 */
typedef struct {
    uint64_t generation;
    char control[XIAOTAI_HW_CTRL_CONTROL_CAP];
    char req_id[XIAOTAI_HW_CTRL_REQ_ID_CAP];
    bool active;
    bool ok;
    char message[XIAOTAI_HW_CTRL_MESSAGE_CAP]; /* 空串省略，最多 160 字符 */
} xiaotai_hw_ctrl_ack_t;
