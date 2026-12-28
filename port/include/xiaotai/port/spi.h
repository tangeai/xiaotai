// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_SPI_API_VERSION_MAJOR 1U
#define XIAOTAI_SPI_API_VERSION_MINOR 1U
#define XIAOTAI_SPI_API_VERSION_PATCH 0U

/* Exclusive controller, no native CS. Board asserts external select after
 * open and releases before close, including on transfer failure. Conflicting
 * opens in either order return XIAOTAI_ERR_BUSY. */
#define XIAOTAI_SPI_CS_EXTERNAL UINT32_MAX

typedef struct xiaotai_spi xiaotai_spi_t;

/* Fixed array stride. NULL tx clocks 0xff, NULL rx discards.
 * Native pulse_cs = 1 releases and reasserts before the next segment.
 * External CS: preflight the whole array and reject any requested pulse
 * with XIAOTAI_ERR_NOT_SUPPORTED before clocking even the first byte.
 * For native CS the last pulse must be zero (XIAOTAI_ERR_INVALID_ARG). */
typedef struct {
    const uint8_t *tx;
    uint8_t *rx;
    uint32_t bytes;
    uint32_t pulse_cs;
} xiaotai_spi_segment_t;

typedef struct {
    xiaotai_err_t (*open)(uint32_t controller, uint32_t cs, uint32_t mode,
                          uint32_t hz, xiaotai_spi_t **out);
    xiaotai_err_t (*transfer)(xiaotai_spi_t *, const xiaotai_spi_segment_t *segments,
                              uint32_t count, uint32_t timeout_ms);
    xiaotai_err_t (*close)(xiaotai_spi_t *);
} xiaotai_spi_ops_t;

/* Optional v1.1 panel transactions. Check SPI minor, feature, full ops_size
 * and every slot. The v1.0 table, segment stride and limit are unchanged.
 * See docs/framework/chip-interface.md for ordering and failure semantics. */
#define XIAOTAI_SPI_PANEL 1U

/* Wire and default initialization profiles, not platform driver IDs.
 * DCS requires an explicit sequence. Only the last profile uses four lanes. */
#define XIAOTAI_SPI_PANEL_DCS    0U
#define XIAOTAI_SPI_PANEL_ST7789 1U
#define XIAOTAI_SPI_PANEL_ST7796 2U
#define XIAOTAI_SPI_PANEL_CO5300 3U

#define XIAOTAI_SPI_PANEL_BGR      1U
#define XIAOTAI_SPI_PANEL_INVERT   2U
#define XIAOTAI_SPI_PANEL_SWAP_XY  4U
#define XIAOTAI_SPI_PANEL_MIRROR_X 8U
#define XIAOTAI_SPI_PANEL_MIRROR_Y 16U

typedef struct xiaotai_spi_panel xiaotai_spi_panel_t;

/* UINT32_MAX for unused pins, external CS or software reset. Width and
 * height precede axis exchange. max_bytes bounds a packed pixel strip. */
typedef struct {
    uint32_t struct_size, profile, controller, mode, hz, sclk, cs, dc;
    uint32_t data[4];
    uint32_t reset, width, height, gap_x, flags, max_bytes;
} xiaotai_spi_panel_config_t;

/* Fixed stride. Send command then bytes parameter octets, then delay. */
typedef struct {
    uint8_t command, bytes;
    uint16_t delay_ms;
    const uint8_t *params;
} xiaotai_spi_panel_cmd_t;

/* Already clipped, half-open, in the visible frame after axis exchange. */
typedef struct {
    uint32_t x, y, width, height;
} xiaotai_spi_panel_rect_t;

#define XIAOTAI_SPI_PANEL_RESET      0U /* value 0 */
#define XIAOTAI_SPI_PANEL_DISPLAY    1U /* 0 off, 1 on */
#define XIAOTAI_SPI_PANEL_SLEEP      2U /* 0 awake, 1 asleep */
#define XIAOTAI_SPI_PANEL_BRIGHTNESS 3U /* 0..100 percent, internal light only */

/* [port task] Exactly once per accepted submit, including cancellation.
 * May precede submit's return. Notify only, never reenter or free the loan. */
typedef void (*xiaotai_spi_panel_done_t)(void *ctx);

/* [task] Serialize per panel. One outstanding strip, including during close.
 * Only wait/cancel OK ends access to pixels and callback context. */
typedef struct {
    xiaotai_spi_ops_t base;
    /* Claim the controller exclusively. Return required pixel address alignment. */
    xiaotai_err_t (*open_panel)(const xiaotai_spi_panel_config_t *, xiaotai_spi_panel_t **out,
                                uint32_t *alignment);
    xiaotai_err_t (*control)(xiaotai_spi_panel_t *, uint32_t op, uint32_t value, uint32_t timeout_ms);
    /* After RESET. NULL,0 selects the profile default. Custom commands replace
     * it entirely. All nested loans end on return, even on timeout. */
    xiaotai_err_t (*init)(xiaotai_spi_panel_t *, const xiaotai_spi_panel_cmd_t *commands,
                          uint32_t count, uint32_t timeout_ms);
    /* Borrow opaque identities for platform binding only. No ownership transfer. */
    xiaotai_err_t (*binding)(xiaotai_spi_panel_t *, void **device, void **io);
    /* Packed high-byte-first RGB565. Failure borrows nothing and never notifies. */
    xiaotai_err_t (*submit)(xiaotai_spi_panel_t *, const xiaotai_spi_panel_rect_t *,
                            const uint8_t *pixels, uint32_t bytes, xiaotai_spi_panel_done_t done,
                            void *ctx);
    /* Drain DMA and notification. Only wait OK publishes the transfer result. */
    xiaotai_err_t (*wait)(xiaotai_spi_panel_t *, uint32_t timeout_ms, xiaotai_err_t *result);
    xiaotai_err_t (*cancel)(xiaotai_spi_panel_t *, uint32_t timeout_ms);
    /* BUSY for an uncollected strip. On failure only drain and retry close. */
    xiaotai_err_t (*close_panel)(xiaotai_spi_panel_t *, uint32_t timeout_ms);
} xiaotai_spi_panel_ops_t;

#ifdef __cplusplus
}
#endif
