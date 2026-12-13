#pragma once
#include <SDL3/SDL.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { DESKTOP_VIDEO_MAX = 256 * 1024 };
bool desktop_video_permission(bool request);
void desktop_video_start(uint32_t generation, bool capture);
void desktop_video_start_mjpeg(uint32_t generation, bool capture);
void desktop_video_stop(void);
bool desktop_video_needs_key(uint32_t generation);
void desktop_video_receive(uint32_t generation, const void *data, size_t length);
size_t desktop_video_take(uint32_t generation, void *out, bool *key, bool lost);
typedef enum {
    DESKTOP_CAMERA_PENDING, DESKTOP_CAMERA_OFF, DESKTOP_CAMERA_ON
} desktop_camera_state_t;
desktop_camera_state_t desktop_video_camera(uint32_t generation);
bool desktop_video_set_camera(uint32_t generation, bool enabled);
void desktop_video_draw(SDL_Renderer *renderer, float scale, uint32_t generation, unsigned angle);
// Snapshot before taking a frame, reserve only after querying SDK backlog.
uint64_t desktop_video_epoch(uint32_t generation);
void *desktop_video_begin_send(uint32_t generation, uint64_t epoch);
void desktop_video_end_send(void *lease);
void desktop_video_clear(void);
int desktop_video_probe(void);

#ifdef __cplusplus
}
#endif
