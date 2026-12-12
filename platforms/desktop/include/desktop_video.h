#pragma once
#include <SDL3/SDL.h>

enum { DESKTOP_VIDEO_MAX = 256 * 1024 };
bool desktop_video_permission(bool request);
void desktop_video_start(uint32_t generation, bool capture);
void desktop_video_start_mjpeg(uint32_t generation, bool capture);
void desktop_video_stop(void);
bool desktop_video_needs_key(uint32_t generation);
void desktop_video_receive(uint32_t generation, const void *data, size_t length);
size_t desktop_video_take(uint32_t generation, void *out, bool *key, bool lost);
void desktop_video_draw(SDL_Renderer *renderer, float scale, uint32_t generation);
void desktop_video_clear(void);
int desktop_video_probe(void);
