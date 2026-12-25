// SPDX-License-Identifier: MIT
/* Compile only. Both M33 audits discover this unit via common/framework/src.
 * Also compiled standalone with ONLY -Icommon/framework/include (no port/,
 * hal/, net/, or vendor include paths) to prove ui_surface.h stays pure C11. */
#include "xiaotai/ui_surface.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(XIAOTAI_OK) || defined(XIAOTAI_ERR_INVALID_ARG)
#error "ui_surface.h must not include port/err.h or any port/ header"
#endif

#if defined(XIAOTAI_DISPLAY_SWAP_BYTES) || defined(XIAOTAI_PIXEL_RGB565)
#error "ui_surface.h must not include hal.h"
#endif

#if defined(XIAOTAI_VIDEO_AREA_MAX) || defined(XIAOTAI_PCMA_RATE_HZ)
#error "ui_surface.h must not include video.h or media headers"
#endif

#ifdef __cplusplus
#define CHECK static_assert
#define ALIGNOF alignof
template <typename A, typename B>
struct xiaotai_ui_surface_same_type {
    static constexpr bool value = false;
};
template <typename A>
struct xiaotai_ui_surface_same_type<A, A> {
    static constexpr bool value = true;
};
#define CHECK_FIELD_TYPE(struct_type, field, expected_type) \
    static_assert(xiaotai_ui_surface_same_type<decltype(((struct_type *)0)->field), expected_type>::value, \
                  #struct_type "." #field " type")
#define CHECK_ARRAY_FIELD(struct_type, field, elem_type, count) \
    static_assert(xiaotai_ui_surface_same_type<decltype(((struct_type *)0)->field), elem_type[count]>::value, \
                  #struct_type "." #field " array")
#else
#define CHECK _Static_assert
#define ALIGNOF _Alignof
#define CHECK_FIELD_TYPE(struct_type, field, expected_type) \
    _Static_assert(_Generic((((struct_type *)0)->field), expected_type: 1, default: 0), \
                   #struct_type "." #field " type")
#define CHECK_ARRAY_FIELD(struct_type, field, elem_type, count) \
    _Static_assert(sizeof(((struct_type *)0)->field) == sizeof(elem_type) * (count) && \
                   _Generic(&(((struct_type *)0)->field), elem_type (*)[count]: 1, default: 0), \
                   #struct_type "." #field " array")
#endif

#ifdef __cplusplus
extern "C" {
#endif
typedef int (*xiaotai_expected_surface_present_fn)(void *, const xiaotai_ui_surface_rect_t *,
                                                   const xiaotai_ui_surface_buffer_t *);
typedef int (*xiaotai_expected_surface_flush_fn)(void *, uint32_t);
typedef int (*xiaotai_expected_surface_vsync_fn)(void *, uint32_t);
typedef int (*xiaotai_expected_surface_acquire_fn)(void *, uint8_t *, uint32_t);
typedef int (*xiaotai_expected_surface_backlight_fn)(void *, uint8_t);
typedef int (*xiaotai_expected_surface_fill_fn)(void *, const xiaotai_ui_surface_buffer_t *,
                                                const xiaotai_ui_surface_rect_t *, uint32_t);
typedef int (*xiaotai_expected_surface_blit_fn)(void *, const xiaotai_ui_surface_buffer_t *,
                                                const xiaotai_ui_surface_rect_t *,
                                                const xiaotai_ui_surface_buffer_t *,
                                                const xiaotai_ui_surface_rect_t *, uint8_t);
#ifdef __cplusplus
}
#endif

/* Version and status codes. */
CHECK(XIAOTAI_UI_SURFACE_VERSION == 1U, "surface version");
CHECK(XIAOTAI_UI_SURFACE_OK == 0, "surface ok is zero");
CHECK(XIAOTAI_UI_SURFACE_ERR_FAIL < 0 &&
      XIAOTAI_UI_SURFACE_ERR_INVALID_ARG < 0 &&
      XIAOTAI_UI_SURFACE_ERR_INVALID_STATE < 0 &&
      XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED < 0 &&
      XIAOTAI_UI_SURFACE_ERR_BUSY < 0 &&
      XIAOTAI_UI_SURFACE_ERR_TIMEOUT < 0,
      "surface error codes negative");

/* Pixel formats and presentation modes. */
CHECK(XIAOTAI_UI_SURFACE_PIXEL_RGB565 == 0 &&
      XIAOTAI_UI_SURFACE_PIXEL_MONO1 == 1 &&
      XIAOTAI_UI_SURFACE_PIXEL_RGB888 == 2 &&
      XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB == 3 &&
      XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 == 4,
      "pixel format enum values");
CHECK(XIAOTAI_UI_SURFACE_PARTIAL == 0 &&
      XIAOTAI_UI_SURFACE_FULL == 1 &&
      XIAOTAI_UI_SURFACE_DIRECT == 2,
      "surface mode enum values");

/* Capability flags: pairwise disjoint single bits covering bits 0..10. */
#define UI_SURF_IS_BIT(b) ((b) != 0U && (((b) & ((b) - 1U)) == 0U))
#define UI_SURF_ALL_FLAGS                                                                             \
    (XIAOTAI_UI_SURFACE_SWAP_BYTES | XIAOTAI_UI_SURFACE_DMA_BUFFER | XIAOTAI_UI_SURFACE_EVEN_COLS |   \
     XIAOTAI_UI_SURFACE_EVEN_ROWS | XIAOTAI_UI_SURFACE_DOUBLE_BUFFER |                                \
     XIAOTAI_UI_SURFACE_SLOW_REFRESH | XIAOTAI_UI_SURFACE_ROUND | XIAOTAI_UI_SURFACE_HAS_TOUCH |      \
     XIAOTAI_UI_SURFACE_DIMMABLE | XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE |                               \
     XIAOTAI_UI_SURFACE_FULL_UI_LIMITED)
#define UI_SURF_ALL_SUM                                                                               \
    (XIAOTAI_UI_SURFACE_SWAP_BYTES + XIAOTAI_UI_SURFACE_DMA_BUFFER + XIAOTAI_UI_SURFACE_EVEN_COLS +   \
     XIAOTAI_UI_SURFACE_EVEN_ROWS + XIAOTAI_UI_SURFACE_DOUBLE_BUFFER +                                \
     XIAOTAI_UI_SURFACE_SLOW_REFRESH + XIAOTAI_UI_SURFACE_ROUND + XIAOTAI_UI_SURFACE_HAS_TOUCH +      \
     XIAOTAI_UI_SURFACE_DIMMABLE + XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE +                               \
     XIAOTAI_UI_SURFACE_FULL_UI_LIMITED)
CHECK(UI_SURF_IS_BIT(XIAOTAI_UI_SURFACE_SWAP_BYTES) &&
      UI_SURF_IS_BIT(XIAOTAI_UI_SURFACE_DMA_BUFFER) &&
      UI_SURF_IS_BIT(XIAOTAI_UI_SURFACE_EVEN_COLS) &&
      UI_SURF_IS_BIT(XIAOTAI_UI_SURFACE_EVEN_ROWS) &&
      UI_SURF_IS_BIT(XIAOTAI_UI_SURFACE_DOUBLE_BUFFER) &&
      UI_SURF_IS_BIT(XIAOTAI_UI_SURFACE_SLOW_REFRESH) &&
      UI_SURF_IS_BIT(XIAOTAI_UI_SURFACE_ROUND) &&
      UI_SURF_IS_BIT(XIAOTAI_UI_SURFACE_HAS_TOUCH) &&
      UI_SURF_IS_BIT(XIAOTAI_UI_SURFACE_DIMMABLE) &&
      UI_SURF_IS_BIT(XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE) &&
      UI_SURF_IS_BIT(XIAOTAI_UI_SURFACE_FULL_UI_LIMITED),
      "surface flags are single bits");
CHECK(UI_SURF_ALL_SUM == UI_SURF_ALL_FLAGS && UI_SURF_ALL_FLAGS == 0x7FFU,
      "surface flags disjoint and cover bits 0..10");

/* Rect layout. */
CHECK_FIELD_TYPE(xiaotai_ui_surface_rect_t, x, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_rect_t, y, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_rect_t, width, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_rect_t, height, uint16_t);
CHECK(offsetof(xiaotai_ui_surface_rect_t, x) == 0 &&
      offsetof(xiaotai_ui_surface_rect_t, y) == 2 &&
      offsetof(xiaotai_ui_surface_rect_t, width) == 4 &&
      offsetof(xiaotai_ui_surface_rect_t, height) == 6 &&
      sizeof(xiaotai_ui_surface_rect_t) == 8U,
      "rect layout");

/* Buffer descriptor layout. */
CHECK_FIELD_TYPE(xiaotai_ui_surface_buffer_t, pixels, void *);
CHECK_FIELD_TYPE(xiaotai_ui_surface_buffer_t, stride_bytes, uint32_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_buffer_t, size_bytes, uint32_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_buffer_t, width, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_buffer_t, height, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_buffer_t, pixel_format, uint8_t);
CHECK_ARRAY_FIELD(xiaotai_ui_surface_buffer_t, reserved, uint8_t, 3);
CHECK(sizeof(xiaotai_ui_surface_buffer_t) <= 32U, "buffer descriptor bounded");

/* Ops and optional 2D accel tables. */
CHECK_FIELD_TYPE(xiaotai_ui_surface_ops_t, present, xiaotai_expected_surface_present_fn);
CHECK_FIELD_TYPE(xiaotai_ui_surface_ops_t, flush, xiaotai_expected_surface_flush_fn);
CHECK_FIELD_TYPE(xiaotai_ui_surface_ops_t, wait_vsync, xiaotai_expected_surface_vsync_fn);
CHECK_FIELD_TYPE(xiaotai_ui_surface_ops_t, acquire_buffer, xiaotai_expected_surface_acquire_fn);
CHECK_FIELD_TYPE(xiaotai_ui_surface_ops_t, set_backlight, xiaotai_expected_surface_backlight_fn);
CHECK_FIELD_TYPE(xiaotai_ui_surface_accel_t, fill, xiaotai_expected_surface_fill_fn);
CHECK_FIELD_TYPE(xiaotai_ui_surface_accel_t, blit, xiaotai_expected_surface_blit_fn);

/* Top-level surface struct fields, version/size prefix, and bounds. */
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, version, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, size, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, phys_width, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, phys_height, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, width, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, height, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, strip_rows, uint16_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, pixel_format, uint8_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, mode, uint8_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, rotation, uint8_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, buffer_count, uint8_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, buffer_align, uint8_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, reserved, uint8_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, transfer_pixels, uint32_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, flags, uint32_t);
CHECK_ARRAY_FIELD(xiaotai_ui_surface_t, framebuffers, xiaotai_ui_surface_buffer_t, 2);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, ops, xiaotai_ui_surface_ops_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, accel, xiaotai_ui_surface_accel_t);
CHECK_FIELD_TYPE(xiaotai_ui_surface_t, ctx, void *);
CHECK(offsetof(xiaotai_ui_surface_t, version) == 0 &&
      offsetof(xiaotai_ui_surface_t, size) == 2 &&
      sizeof(xiaotai_ui_surface_t) <= 256U &&
      sizeof(xiaotai_ui_surface_t) <= UINT16_MAX,
      "surface prefix and size bound");
CHECK(sizeof(struct xiaotai_ui_surface_rect) == sizeof(xiaotai_ui_surface_rect_t) &&
      sizeof(struct xiaotai_ui_surface_buffer) == sizeof(xiaotai_ui_surface_buffer_t) &&
      sizeof(struct xiaotai_ui_surface_ops) == sizeof(xiaotai_ui_surface_ops_t) &&
      sizeof(struct xiaotai_ui_surface_accel) == sizeof(xiaotai_ui_surface_accel_t) &&
      sizeof(struct xiaotai_ui_surface) == sizeof(xiaotai_ui_surface_t),
      "struct tags match typedefs");

/* Verify zero-init leaves optional accel callbacks NULL (software fallback). */
#ifdef __cplusplus
extern "C"
#endif
bool xiaotai_ui_surface_contract_check_init(void);

#ifdef __cplusplus
extern "C"
#endif
bool xiaotai_ui_surface_contract_check_init(void)
{
#ifdef __cplusplus
    const xiaotai_ui_surface_t surface{};
#else
    const xiaotai_ui_surface_t surface = {0};
#endif
    return surface.version == 0U && surface.size == 0U &&
           surface.ops.present == NULL && surface.ops.flush == NULL &&
           surface.ops.wait_vsync == NULL && surface.ops.acquire_buffer == NULL &&
           surface.ops.set_backlight == NULL &&
           surface.accel.fill == NULL && surface.accel.blit == NULL &&
           surface.ctx == NULL;
}
