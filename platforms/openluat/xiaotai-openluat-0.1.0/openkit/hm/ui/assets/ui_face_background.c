/* Generated from tangeai/xiaotai-esp32 starter_product_p4_background.inc.
 * Original P4 center 0x1C1F22 / edge 0x101315, radius thresholds 40000/65536,
 * cubic smoothstep, C truncation and LVGL 8.3.10 RGB565 mixing preserved.
 * Logical 320x240. The original pixel array remains the resource source;
 * resource_store/prepare_external_assets.py exports the matching Flash bytes.
 */
#include "ui_face_background.h"
#ifndef TIRTC_EXTERNAL_UI_ASSETS
const uint16_t ui_face_background_pixels[320 * 240] = {
#include "resources/ui_face_background_pixels_00.inc"
#include "resources/ui_face_background_pixels_01.inc"
};
#else
const uint16_t *ui_face_background_pixels;
#endif
lv_img_dsc_t ui_face_background_image = {
    .header.always_zero = 0,
    .header.w = 320,
    .header.h = 240,
    .header.cf = LV_IMG_CF_TRUE_COLOR,
    .data_size = 320U * 240U * 2U,
#ifdef TIRTC_EXTERNAL_UI_ASSETS
    .data = NULL
#else
    .data = (const uint8_t *)ui_face_background_pixels
#endif
};

#ifdef TIRTC_EXTERNAL_UI_ASSETS
int ui_face_set_background(const uint16_t *pixels, uint32_t length)
{
    if (!pixels || length != 320U * 240U * 2U) return -1;
    ui_face_background_pixels = pixels;
    ui_face_background_image.data = (const uint8_t *)pixels;
    return 0;
}
#endif
