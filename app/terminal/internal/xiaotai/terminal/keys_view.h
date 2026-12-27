// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* The compact display consumes these rows on its own UI task. */
typedef struct {
    uint8_t x, y, scale;
    char text[10];
} xt_keys_line_t;

typedef struct {
    uint8_t count;
    xt_keys_line_t lines[7];
} xt_keys_view_t;

void xt_keys_home(xt_keys_view_t *view, uint8_t selected, const char *network,
                  const char *wechat, const char *clock_text);
void xt_keys_settings(xt_keys_view_t *view, uint8_t selected, uint8_t speaker, uint8_t mic);

/* Native inputs are copied into these views. Provisioning credentials and
 * transport handles stay with their owners. */
typedef enum {
    XT_NET_INIT,
    XT_NET_REGISTERING,
    XT_NET_DATA_CALL,
    XT_NET_TIME_SYNC,
    XT_NET_READY,
    XT_NET_RETRY,
} xt_keys_network_t;

typedef enum {
    XT_BIND_IDLE,
    XT_BIND_WAIT_NETWORK,
    XT_BIND_DISCOVERING,
    XT_BIND_REPORTING,
    XT_BIND_WAIT_GRANT,
    XT_BIND_VERIFYING,
    XT_BIND_BOUND,
    XT_BIND_RESTARTING,
    XT_BIND_ERROR,
} xt_keys_binding_state_t;

typedef struct {
    xt_keys_binding_state_t state;
    char code[7];
    uint16_t seconds_left;
    int error;
} xt_keys_binding_t;

typedef struct {
    int hour, minute;
} xt_keys_clock_t;

/* Wired before interrupts are enabled. Optional actions are only used
 * when their feature is included in the product. */
typedef struct {
    int (*start)(void);
    bool (*ready)(void);
    void (*begin)(void);
    void (*text)(uint32_t x, uint32_t y, const char *text, uint8_t scale);
    void (*center)(uint32_t y, const char *text, uint8_t scale);
    void (*end)(void);
    bool (*back_down)(void);
    xt_keys_network_t (*network)(void);
    bool (*online)(void);
    bool (*clock)(xt_keys_clock_t *time);
    void (*binding)(xt_keys_binding_t *view);
    void (*request_binding)(void);
    bool (*wait_idle)(uint32_t timeout_ms);
    uint8_t initial_mic;
} xt_keys_services_t;

extern const xt_keys_services_t xt_keys_services;
