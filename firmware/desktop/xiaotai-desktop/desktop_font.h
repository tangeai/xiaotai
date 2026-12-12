#ifndef XIAOTAI_DESKTOP_FONT_H
#define XIAOTAI_DESKTOP_FONT_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct desktop_font desktop_font_t;

desktop_font_t *desktop_font_create(SDL_Renderer *renderer);
void desktop_font_destroy(desktop_font_t *font);

int desktop_font_measure(const char *utf8, float scale);
void desktop_font_draw(desktop_font_t *font, SDL_Renderer *renderer,
                       float x, float y, float scale, SDL_Color color,
                       const char *utf8);
void desktop_font_draw_centered(desktop_font_t *font, SDL_Renderer *renderer,
                                SDL_FRect box, float scale, SDL_Color color,
                                const char *utf8);
int desktop_font_draw_wrapped(desktop_font_t *font, SDL_Renderer *renderer,
                              float x, float y, float max_w, int max_lines,
                              float scale, SDL_Color color, const char *utf8);
void desktop_font_draw_qr(SDL_Renderer *renderer, float x, float y, float module_px);

#endif
