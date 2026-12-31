// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/pwm.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Jadard JD9165 / JD9165BA portable MIPI-DSI control-plane driver.
 *
 * Ownership & concurrency contract:
 * - Private task-context API (never ISR); caller serializes multi-thread calls.
 * - Zero-initialize jd9165_t once before first open.
 * - Owned control handles: open acquires the MIPI-DSI command endpoint and any
 *   configured reset/backlight GPIO or PWM handles from the L7 chip capability
 *   table and releases them on open failure rollback or jd9165_close.
 * - Board/assembly owns power rail sequencing and MIPI-DPI video scanout
 *   (display stream); open this control driver before starting video scanout
 *   and close it after video scanout stops.
 * - cfg->init_cmds (if supplied) is borrowed only for the duration of open and
 *   should configure vendor pages/panel tuning registers excluding SLPOUT (0x11)
 *   and DISPON (0x29), which open issues explicitly with enforced settle waits.
 * - Anti-white-screen gate: open always leaves backlight OFF. Call
 *   jd9165_frame_ready after the first valid frame/clear is scanning out to
 *   enable backlight output without boot flash.
 * - Backlight PWM: prefers PWM 1.1 (XIAOTAI_PWM_CONFIG) open_config/close_at
 *   when advertised by L7 and holds the PWM handle across the full open..close
 *   lifecycle for glitch-free active-high and active-low off parking. Falls
 *   back to PWM 1.0 open/set/close otherwise; note that v1.0 ports park pins
 *   physically LOW on pwm_ops->close, so active-low PWM backlights require a
 *   PWM 1.1 port to stay OFF after jd9165_close.
 * - Timeout budget (timeout_ms) covers the full operation including hardware
 *   waits: 0 polls without blocking (any call requiring a wait returns
 *   XIAOTAI_ERR_TIMEOUT with zero delay), XIAOTAI_WAIT_FOREVER waits without
 *   limit. Runtime bus/GPIO/PWM failures disable backlight and latch
 *   JD9165_FAULT until jd9165_close releases all handles. */

enum {
    JD9165_MIN_DSI_LIMIT = 1U,       /* Minimum DCS parameter capacity for custom init */
    JD9165_DEFAULT_DSI_LIMIT = 14U,  /* Max DCS parameter payload in default JD9165BA init */
    JD9165_MAX_INIT_CMDS = 256U,     /* Sanity upper bound on caller init_cmds entries */
    JD9165_MIN_LANES = 2U,           /* JD9165BA Page 1 reg 0x0B supports 2..4 DSI lanes */
    JD9165_MAX_LANES = 4U,
    JD9165_MAX_BACKLIGHT_PERCENT = 100U,
    JD9165_PAGE_USER = 0x00U,        /* User / standard MIPI-DCS command page */
    JD9165_MADCTL_GS = 0x01U,        /* Bit 0: Gate scan direction (mirror_y) */
    JD9165_MADCTL_SS = 0x02U,        /* Bit 1: Source scan direction (mirror_x) */
    JD9165_MADCTL_BGR = 0x08U,       /* Bit 3: BGR color filter order */
    JD9165_RESET_PRE_MS = 5U,        /* Inactive lead time before asserting HW reset */
    JD9165_RESET_HOLD_MS = 10U,      /* Minimum HW reset pulse width */
    JD9165_HW_RESET_SETTLE_MS = 120U,/* Post-HW-reset boot settling time */
    JD9165_SW_RESET_SETTLE_MS = 120U,/* Post-SWRESET (0x01) settling time */
    JD9165_SLEEP_SETTLE_MS = 120U,   /* Post-SLPIN / SLPOUT settling time */
    JD9165_DISPON_SETTLE_MS = 20U    /* Post-DISPON settling time */
};

typedef struct {
    uint8_t cmd;
    uint8_t len;
    uint16_t delay_ms;
    const uint8_t *params;
} jd9165_init_cmd_t;

typedef struct {
    uint32_t endpoint;               /* L7 MIPI-DSI endpoint index */
    uint16_t native_width;           /* Native panel width in pixels (> 0) */
    uint16_t native_height;          /* Native panel height in pixels (> 0) */
    uint16_t rotation;               /* Clockwise logical rotation: 0, 90, 180, or 270 */
    uint8_t lanes;                   /* MIPI-DSI lanes for default init: 0 (default 2), 2, 3, or 4 */
    int reset_pin;                   /* Dedicated reset GPIO pin, or -1 to use DCS SWRESET */
    bool reset_active_high;          /* false = active-low reset (default), true = active-high */
    int backlight_pin;               /* Optional backlight GPIO/PWM pin, or -1 if external */
    uint32_t backlight_hz;           /* 0 = GPIO on/off; > 0 = PWM frequency in Hz */
    bool backlight_active_low;       /* true = LOW turns backlight ON, HIGH turns it OFF */
    bool bgr;                        /* MADCTL.BGR: false = RGB, true = BGR */
    bool mirror_x;                   /* MADCTL.SS (bit 1) initial horizontal mirror */
    bool mirror_y;                   /* MADCTL.GS (bit 0) initial vertical mirror */
    bool invert;                     /* Initial display inversion: INVON (0x21) vs INVOFF (0x20) */
    const jd9165_init_cmd_t *init_cmds; /* Optional custom vendor table, borrowed during open only */
    size_t init_cmds_count;          /* Entry count for init_cmds (must be 0 when init_cmds is NULL) */
} jd9165_config_t;

#define JD9165_CONFIG_DEFAULT(ep, w, h)                                             \
    {                                                                               \
        (ep), (w), (h), 0U, 2U, -1, false, -1, 0U, false,                           \
        false, false, false, false, NULL, 0U                                        \
    }

typedef enum {
    JD9165_CLOSED = 0,
    JD9165_ACTIVE = 1,
    JD9165_SLEEP = 2,
    JD9165_FAULT = 3,
    JD9165_BUSY = 4
} jd9165_state_t;

typedef struct {
    jd9165_state_t state;
    jd9165_config_t cfg;
    const xiaotai_dsi_ops_t *dsi_ops;
    const xiaotai_gpio_ops_t *gpio_ops;
    const xiaotai_pwm_ops_t *pwm_ops;
    const xiaotai_pwm_config_ops_t *pwm_cfg_ops;
    xiaotai_dsi_t *dsi;
    xiaotai_gpio_t *reset_gpio;
    xiaotai_gpio_t *bl_gpio;
    xiaotai_pwm_t *bl_pwm;
    uint8_t madctl;
    uint8_t brightness_percent;
    bool display_on;
    bool inverted;
    bool frame_ready;
    bool bl_pwm_closing;
} jd9165_t;

typedef struct {
    const char *model;
    xiaotai_err_t (*open)(jd9165_t *dev, xiaotai_chip_query_t query,
                          const jd9165_config_t *cfg, uint32_t timeout_ms);
} jd9165_driver_t;

/* Model-registered driver descriptor covering Jadard JD9165 / JD9165BA panels. */
extern const jd9165_driver_t jd9165_driver;

/* Returns logical dimensions after clockwise rotation (90/270 swaps width and height).
 * Valid in ACTIVE or SLEEP state. On error preserves *width and *height. */
xiaotai_err_t jd9165_logical_size(const jd9165_t *dev, uint16_t *width, uint16_t *height);

/* Anti-white-screen gate: open always leaves backlight OFF. Call after the first
 * valid frame/clear is scanning out to unlock and set backlight to initial_percent (0..100). */
xiaotai_err_t jd9165_frame_ready(jd9165_t *dev, uint8_t initial_percent, uint32_t timeout_ms);

/* Sets backlight brightness in 0..100%. Requires JD9165_ACTIVE; values > 0 require
 * jd9165_frame_ready to have succeeded first. When display emission is blanked, the
 * requested level is saved without lighting the panel until jd9165_display(true). */
xiaotai_err_t jd9165_set_backlight_percent(jd9165_t *dev, uint8_t percent, uint32_t timeout_ms);

/* Controls panel display emission via DISPON (0x29) / DISPOFF (0x28) in ACTIVE state.
 * Blanking disables backlight; unblanking restores backlight only if frame_ready.
 * Idempotent when the display state already matches. */
xiaotai_err_t jd9165_display(jd9165_t *dev, bool on, uint32_t timeout_ms);

/* Updates MADCTL (0x36) horizontal/vertical mirror bits (SS/GS) while preserving BGR.
 * Valid in ACTIVE state. */
xiaotai_err_t jd9165_set_mirror(jd9165_t *dev, bool mirror_x, bool mirror_y, uint32_t timeout_ms);

/* Controls color inversion via INVON (0x21) / INVOFF (0x20) in ACTIVE state. */
xiaotai_err_t jd9165_invert(jd9165_t *dev, bool invert, uint32_t timeout_ms);

/* Panel sleep/wake transition:
 * - awake=false (ACTIVE -> SLEEP): disables backlight, sends DISPOFF (if on) + SLPIN + 120 ms.
 * - awake=true  (SLEEP -> ACTIVE): selects Page 0, sends SLPOUT + 120 ms, restores COLMOD/MADCTL/INV,
 *   sends DISPON + 20 ms (if display was on), and restores backlight if frame_ready and display_on.
 * Idempotent when already in the target power state. */
xiaotai_err_t jd9165_power(jd9165_t *dev, bool awake, uint32_t timeout_ms);

/* Shuts down an active panel (backlight off, DISPOFF if on, SLPIN + 120 ms) and releases
 * all owned DSI/GPIO/PWM handles. Retryable if a handle close fails; idempotent once CLOSED. */
xiaotai_err_t jd9165_close(jd9165_t *dev, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
