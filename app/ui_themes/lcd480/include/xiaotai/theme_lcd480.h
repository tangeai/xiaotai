// SPDX-License-Identifier: MIT
#pragma once
/* Large colour theme built on xiaotai/theme_lcd.h. HOME and CLOCK add
 * a background, HOME shows the clock and VIDEO puts the picture below
 * controls. The kit supplies the emotions.
 *
 * Match uses logical dimensions. NULL and SLOW_REFRESH always score 0.
 * RGB565 retains its landscape rule: width > height, at least 480x320,
 * 100 at 480x320 and 60 otherwise. RGB565 squares still score 0 here.
 * The compact theme keeps its 300..480 square range.
 *
 * Square extension (contract only until the renderer supports it):
 * XRGB8888, width == height in [SQUARE_MIN, SQUARE_MAX], rectangular
 * viewport (ROUND clear), unrotated synchronous PARTIAL (no flush),
 * SWAP_BYTES clear. Score 100 at 720x720, 60 for other eligible squares.
 * Everything else scores 0, including portrait and landscape XRGB8888.
 * Scoring needs no live device, touch or video callbacks. HAS_TOUCH
 * requires an input poll at live installation. Poll and present on the
 * task that opened the surface. Drain buffered input (MORE) within a
 * bounded budget. Stop rendering before uninstall and close. Registration,
 * available memory and media geometry are separate admission checks.
 *
 * For side N, map the kit's 320x240 page to the entire square. Map each
 * half-open box edge independently with floor(x*N/320), floor(y*N/240)
 * in wide arithmetic, then clip to [0,N) on both axes. The centre maps
 * to (360,360) at N=720. Keep faces proportional and custom templates in
 * display pixels. Touch, injected pointers and control bounds already use
 * those pixels, with origin at top left. Never scale input a second time.
 * Reject out-of-range injections (XIAOTAI_ERR_INVALID_ARG), cancel a
 * contact leaving the display and keep the last valid point on release. */
#include "xiaotai/port/err.h"
#include "xiaotai/ui_theme.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_THEME_LCD480_NAME "lcd480"

/* Above compact's largest side. A packed XRGB8888 row must fit the
 * 16-bit image stride. These are layout bounds, not memory guarantees. */
#define XIAOTAI_THEME_LCD480_SQUARE_MIN 481U
#define XIAOTAI_THEME_LCD480_SQUARE_DESIGN 720U
#define XIAOTAI_THEME_LCD480_SQUARE_MAX (UINT16_MAX / 4U)

extern const xiaotai_theme_t xiaotai_theme_lcd480;

/* [any] Pure geometry query shared by the video widget and the adapter
 * sizing its canvas before the first refresh. On XIAOTAI_OK, RGB565
 * uses the full display. A square uses [0,N) by
 * [floor(82*N/720), floor(594*N/720)), i.e. (0,82,720,512) at design
 * size. The header and bottom controls remain outside the picture.
 * XIAOTAI_ERR_INVALID_ARG for NULL arguments, zero width or height, or
 * rotation > 3. XIAOTAI_ERR_NOT_SUPPORTED for every other non-match.
 * Leave *out untouched on failure. No surface registration or allocation.
 *
 * Implement the query with match and the kit layout, then connect the
 * native video painter and single-owner display/input adapter. Verify
 * both formats and compare touch, clipping and video with the existing
 * renderer before switching the startup selection. */
xiaotai_err_t xiaotai_theme_lcd480_video_area(const xiaotai_ui_surface_t *display,
                                             xiaotai_ui_surface_rect_t *out);

/* Lifecycle unit "theme_lcd480" (theme.json): registers the theme with the UI
 * system. */
xiaotai_err_t xiaotai_engine_theme_lcd480_init(void);

#ifdef __cplusplus
}
#endif
