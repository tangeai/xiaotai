#ifndef XIAOTAI_DESKTOP_GFX_H
#define XIAOTAI_DESKTOP_GFX_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

#include "desktop_ui_logic.h"

typedef struct desktop_gfx desktop_gfx_t;

desktop_gfx_t *desktop_gfx_create(SDL_Renderer *renderer, float scale_px_per_unit);
void desktop_gfx_destroy(desktop_gfx_t *gfx);
void desktop_gfx_set_scale(desktop_gfx_t *gfx, float scale_px_per_unit);

void desktop_gfx_fill_bg(desktop_gfx_t *gfx, uint32_t rgb);
void desktop_gfx_rounded_rect(desktop_gfx_t *gfx,
                              float x, float y, float w, float h, float radius,
                              uint32_t fill_rgb, uint8_t fill_a,
                              uint32_t border_rgb, uint8_t border_a, float border_w);
void desktop_gfx_circle(desktop_gfx_t *gfx,
                        float cx, float cy, float radius,
                        uint32_t fill_rgb, uint8_t fill_a,
                        uint32_t border_rgb, uint8_t border_a, float border_w);

void desktop_gfx_robot_mark(desktop_gfx_t *gfx, float x, float y);
void desktop_gfx_wechat_source_mark(desktop_gfx_t *gfx, float x, float y);
void desktop_gfx_wifi_icon(desktop_gfx_t *gfx, float x, float y, uint32_t rgb);
void desktop_gfx_chevron_left(desktop_gfx_t *gfx, float cx, float cy, uint32_t rgb);
void desktop_gfx_wechat_call_button(desktop_gfx_t *gfx, float x, float y,
                                    bool enabled, bool hovered);
void desktop_gfx_menu_dots_button(desktop_gfx_t *gfx, float x, float y, bool hovered);
void desktop_gfx_wechat_qr(desktop_gfx_t *gfx, float x, float y, float size);
void desktop_gfx_verification_code(desktop_gfx_t *gfx, float x, float y, float w, float h,
                                   const char *code, uint32_t rgb);

void desktop_gfx_face(desktop_gfx_t *gfx,
                      float x, float y, float w, float h,
                      const desktop_expression_geometry_t *geom,
                      uint32_t dot_columns,
                      uint32_t bg_rgb);

#endif
