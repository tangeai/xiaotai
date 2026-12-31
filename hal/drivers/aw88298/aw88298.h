// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/i2c.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Awinic AW88298 (Datasheet V1.6) I2C Smart-K Digital Audio Amplifier.
 *
 * Ownership & concurrency contract:
 * - Private task-context API (never ISR); caller serializes multi-thread calls.
 * - Zero-initialize aw88298_t once before first open.
 * - Borrowed bus & GPIO ownership: open borrows an already-open xiaotai_i2c_t
 *   handle (<= 400 kHz, exclusive access to 7-bit address 0x34..0x37) and an
 *   optional already-open active-low RSTN output xiaotai_gpio_t handle until
 *   aw88298_close succeeds. The driver never opens, owns, or closes them.
 * - Board/assembly owns power sequencing (VDD 3.0..5.5 V, DVDD 1.65..1.95 V,
 *   VDDIO 1.65..3.6 V) and synchronous I2S clocks (BCK/WCK). When cfg->reset
 *   is NULL, board/assembly must release RSTN HIGH > 1 ms before calling open.
 * - open and wake leave the amplifier hardware-muted (SYSCTRL2.HMUTE = 1) for
 *   pop-click safety; call aw88298_set_mute(dev, false, timeout_ms) once the
 *   I2S audio stream is ready.
 * - timeout_ms covers the full operation including waits: 0 polls without
 *   blocking (never calls xiaotai_delay_ms); XIAOTAI_WAIT_FOREVER (UINT32_MAX)
 *   waits indefinitely.
 * - Failed open performs best-effort mute/power-down if registers were written
 *   and returns dev to AW88298_CLOSED without retaining borrowed handles.
 * - On runtime write I/O failure, driver attempts best-effort mute/power-down
 *   and enters AW88298_FAULT; retry aw88298_close until XIAOTAI_OK before
 *   releasing the borrowed bus. */

enum {
    AW88298_I2C_ADDR_MIN = 0x34U,     /* AD2=0, AD1=0 (datasheet Table 4) */
    AW88298_I2C_ADDR_DEFAULT = 0x36U, /* AD2=1, AD1=0 */
    AW88298_I2C_ADDR_MAX = 0x37U,     /* AD2=1, AD1=1 */
    AW88298_CHIP_ID = 0x1852U,        /* Reg 0x00 IDCODE (datasheet p. 31) */
    AW88298_MAX_I2C_HZ = 400000U,     /* Fast-mode I2C ceiling (p. 10) */

    AW88298_BOOST_VOUT_MIN_MV = 5000U,
    AW88298_BOOST_VOUT_DEFAULT_MV = 9500U,
    AW88298_BOOST_VOUT_MAX_MV = 10250U,
    AW88298_BOOST_VOUT_STEP_MV = 125U,

    AW88298_IPEAK_MIN_MA = 1500U,
    AW88298_IPEAK_DEFAULT_MA = 3500U,
    AW88298_IPEAK_MAX_MA = 4250U,
    AW88298_IPEAK_STEP_MA = 250U,

    AW88298_HW_RESET_LOW_MS = 10U,
    AW88298_HW_RESET_SETTLE_MS = 50U,
    AW88298_SOFT_RESET_MS = 2U
};

/* Signed digital volume bounds in 0.5 dB steps (HAGCCFG4.VOL, datasheet p. 35). */
enum {
    AW88298_VOL_MIN_HALF_DB = -192,    /* -96.0 dB (HAGCCFG4.VOL = 0xFC) */
    AW88298_VOL_MAX_HALF_DB = 0,       /*   0.0 dB (HAGCCFG4.VOL = 0x00) */
    AW88298_VOL_DEFAULT_HALF_DB = -48  /* -24.0 dB conservative default */
};

/* SYSST (0x01) read-only status bits (datasheet p. 31). */
enum {
    AW88298_SYSST_PLLS = (1U << 0),      /* PLL locked */
    AW88298_SYSST_OTHS = (1U << 1),      /* Die temperature > 160 C */
    AW88298_SYSST_CLIP_PRES = (1U << 2), /* Amplifier clipping pre-status */
    AW88298_SYSST_OCDS = (1U << 3),      /* Amplifier over-current */
    AW88298_SYSST_CLKS = (1U << 4),      /* Internal clocks stable */
    AW88298_SYSST_NOCLKS = (1U << 5),    /* PLL reference clock missing */
    AW88298_SYSST_CLIPS = (1U << 7),     /* Amplifier clipping */
    AW88298_SYSST_SWS = (1U << 8),       /* Amplifier switching active */
    AW88298_SYSST_BSTS = (1U << 9),      /* Boost startup finished */
    AW88298_SYSST_OVPS = (1U << 10),     /* Boost OVP active */
    AW88298_SYSST_BSTOCS = (1U << 11),   /* Boost over-current */
    AW88298_SYSST_ADPS = (1U << 13),     /* Boost adaptive active */
    AW88298_SYSST_UVLS = (1U << 14),     /* VDD < 2.8 V under-voltage */
    AW88298_SYSST_OVP2S = (1U << 15)     /* Boost OVP2 active */
};

typedef enum {
    AW88298_FMT_I2S = 0,
    AW88298_FMT_LEFT_JUSTIFIED = 1,
    AW88298_FMT_RIGHT_JUSTIFIED = 2
} aw88298_format_t;

typedef enum {
    AW88298_CH_MONO_MIX = 0, /* (L + R) / 2 */
    AW88298_CH_LEFT = 1,
    AW88298_CH_RIGHT = 2
} aw88298_channel_t;

typedef enum {
    AW88298_BOOST_TRANSPARENT = 0, /* Pass-through VDD -> PVDD (conservative default) */
    AW88298_BOOST_FORCE = 1,
    AW88298_BOOST_SMART_1 = 2,
    AW88298_BOOST_SMART_2 = 3
} aw88298_boost_mode_t;

typedef enum {
    AW88298_MODE_SPEAKER = 0,
    AW88298_MODE_RECEIVER = 1
} aw88298_output_mode_t;

typedef struct {
    uint32_t address;            /* 0 (default 0x36) or 0x34..0x37 */
    uint32_t rate_hz;            /* 0 (default 16000) or 8000..192000 supported rate */
    uint32_t bits;               /* 0 (default 16) or 16, 20, 24, 32 */
    uint32_t bck_fs;             /* 0 (auto >= 2*bits) or 32, 48, 64 */
    aw88298_format_t format;     /* I2S / Left-Justified / Right-Justified */
    aw88298_channel_t channel;   /* Mono mix / Left / Right */
    aw88298_boost_mode_t boost;  /* Transparent (default) / Force / Smart1 / Smart2 */
    aw88298_output_mode_t mode;  /* Speaker / Receiver */
    uint32_t boost_vout_mv;      /* 0 (default 9500) or 5000..10250 step 125 mV */
    uint32_t boost_ipeak_ma;     /* 0 (default 3500) or 1500..4250 step 250 mA */
    int16_t initial_vol_half_db; /* -192..0 (-96.0..0.0 dB) */
    bool input_atten_6db;        /* I2SCTRL.INPLEV: -6 dB input attenuation */
    bool hdcc_enable;            /* SYSCTRL2.HDCCE: hardware DC cancel */
    bool bck_invert;             /* SYSCTRL.BCKINV: invert bit clock */
    bool ws_invert;              /* SYSCTRL.WSINV: swap L/R word select */
    xiaotai_gpio_t *reset;       /* Optional borrowed active-low RSTN GPIO */
} aw88298_config_t;

#define AW88298_CONFIG_DEFAULT                                                                   \
    {                                                                                            \
        AW88298_I2C_ADDR_DEFAULT, 16000U, 16U, 0U, AW88298_FMT_I2S, AW88298_CH_MONO_MIX,         \
        AW88298_BOOST_TRANSPARENT, AW88298_MODE_SPEAKER, AW88298_BOOST_VOUT_DEFAULT_MV,          \
        AW88298_IPEAK_DEFAULT_MA, AW88298_VOL_DEFAULT_HALF_DB, false, false, false, false, NULL  \
    }

typedef enum {
    AW88298_CLOSED = 0,
    AW88298_ACTIVE = 1,
    AW88298_STANDBY = 2,
    AW88298_FAULT = 3,
    AW88298_BUSY = 4
} aw88298_state_t;

typedef struct {
    uint16_t sysst;   /* Raw SYSST (0x01) bitmask */
    uint16_t vdd_mv;  /* Battery / VDD voltage in mV (0..6025 mV, reg 0x12) */
    uint16_t pvdd_mv; /* Boost / PVDD voltage in mV (0..12050 mV, reg 0x14) */
    int16_t temp_c;   /* Die temperature in deg C (10-bit signed, reg 0x13) */
} aw88298_telemetry_t;

typedef struct {
    aw88298_state_t state;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *i2c;
    xiaotai_gpio_t *reset;
    const xiaotai_gpio_ops_t *gpio;
    uint32_t address;
    uint16_t sysctrl_base;  /* SYSCTRL (0x04) static mode bits + reserved 0x4000 */
    uint16_t sysctrl2_base; /* SYSCTRL2 (0x05) static bits excluding HMUTE */
    uint16_t i2sctrl;       /* Cached I2SCTRL (0x06) */
    uint16_t bstctrl2;      /* Cached BSTCTRL2 (0x61) */
    int16_t vol_half_db;    /* -192..0 (-96.0..0.0 dB) */
    bool muted;
} aw88298_t;

typedef struct {
    const char *model;
    int (*open)(aw88298_t *dev, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                const aw88298_config_t *cfg, uint32_t timeout_ms);
} aw88298_driver_t;

extern const aw88298_driver_t aw88298_driver;

/* Controls hardware mute (SYSCTRL2.HMUTE). Allowed in AW88298_ACTIVE. */
int aw88298_set_mute(aw88298_t *dev, bool mute, uint32_t timeout_ms);

/* Sets digital volume in half-dB steps: [-192, 0] (-96.0 dB .. 0.0 dB).
 * Encodes HAGCCFG4.VOL per datasheet p. 35 ([7:4] = -6 dB, [3:0] = -0.5 dB).
 * Allowed in AW88298_ACTIVE. */
int aw88298_set_volume(aw88298_t *dev, int half_db, uint32_t timeout_ms);

/* Maps 0..100 percent linearly across -96.0..0.0 dB (nearest 0.5 dB). */
int aw88298_set_volume_percent(aw88298_t *dev, int percent, uint32_t timeout_ms);

/* Reads HAGCCFG4 (0x0C) and decodes current volume in half-dB [-192, 0].
 * Allowed in AW88298_ACTIVE or AW88298_STANDBY. Error preserves *half_db. */
int aw88298_get_volume(aw88298_t *dev, int *half_db, uint32_t timeout_ms);

/* Updates I2S sample rate, data width (16/20/24/32), and BCK ratio (0=auto or
 * 32/48/64 fs) in I2SCTRL (0x06). Allowed in AW88298_ACTIVE or AW88298_STANDBY.
 * Mute or enter standby before changing live clocks on hardware. */
int aw88298_set_i2s_clock(aw88298_t *dev, uint32_t rate_hz, uint32_t bits, uint32_t bck_fs,
                          uint32_t timeout_ms);

/* Reads SYSST (0x01) status bitmask. Allowed in ACTIVE or STANDBY. Error preserves *sysst. */
int aw88298_get_status(aw88298_t *dev, uint16_t *sysst, uint32_t timeout_ms);

/* Reads SYSST (0x01), VDD (0x12), TEMP (0x13), and PVDD (0x14).
 * Allowed in ACTIVE or STANDBY. Error preserves *out. */
int aw88298_get_telemetry(aw88298_t *dev, aw88298_telemetry_t *out, uint32_t timeout_ms);

/* Enters low-power Standby mode: sets HMUTE=1, then AMPPD=1, PWDN=1, I2SEN=0.
 * Allowed in AW88298_ACTIVE. */
int aw88298_standby(aw88298_t *dev, uint32_t timeout_ms);

/* Wakes from AW88298_STANDBY to AW88298_ACTIVE (datasheet Table 2: HMUTE=1 ->
 * PWDN=0, I2SEN=1 -> AMPPD=0). Leaves playback muted; call set_mute(false) to unmute. */
int aw88298_wake(aw88298_t *dev, uint32_t timeout_ms);

/* Mutes, powers down (AMPPD=1, PWDN=1, I2SEN=0), and detaches borrowed handles
 * without closing them. Idempotent when already closed. On I2C failure remains
 * in AW88298_FAULT so caller can retry close before releasing the bus. */
int aw88298_close(aw88298_t *dev, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
