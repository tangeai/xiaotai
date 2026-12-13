#ifndef XIAOTAI_DESKTOP_DEVICES_H
#define XIAOTAI_DESKTOP_DEVICES_H

#include <SDL3/SDL.h>

typedef enum {
    DESKTOP_DEVICE_MISSING,
    DESKTOP_DEVICE_DETECTED,
    DESKTOP_DEVICE_PENDING,
    DESKTOP_DEVICE_DENIED,
    DESKTOP_DEVICE_STARTING,
    DESKTOP_DEVICE_OPEN,
    DESKTOP_DEVICE_FAILED,
} desktop_device_status_t;

typedef enum {
    DESKTOP_MICROPHONE,
    DESKTOP_SPEAKER,
    DESKTOP_CAMERA,
    DESKTOP_DEVICE_COUNT,
} desktop_device_kind_t;

typedef struct {
    desktop_device_status_t status;
    int count;
    char name[128];
} desktop_device_info_t;

typedef struct {
    desktop_device_info_t info[DESKTOP_DEVICE_COUNT];
    bool requested[DESKTOP_DEVICE_COUNT];
    bool audio_initialized, camera_initialized, camera_has_frame;
    SDL_AudioStream *capture, *playback;
    SDL_Camera *camera;
    SDL_CameraID camera_id, denied_camera;
    unsigned threshold, level, peak;
    Uint64 last_sound_ms, captured_bytes, next_audio_poll;
} desktop_devices_t;

void desktop_devices_init(desktop_devices_t *devices);
void desktop_devices_event(desktop_devices_t *devices, const SDL_Event *event);
void desktop_devices_toggle(desktop_devices_t *devices, desktop_device_kind_t kind);
void desktop_devices_rescan(desktop_devices_t *devices);
void desktop_devices_update(desktop_devices_t *devices);
void desktop_devices_close(desktop_devices_t *devices);
const char *desktop_device_status_name(desktop_device_status_t status);

#if defined(__APPLE__)
desktop_device_status_t desktop_microphone_permission(bool request);
desktop_device_status_t desktop_camera_permission(bool request);

/* Ask once per launch and never stack two macOS consent sheets. */
static inline desktop_device_kind_t desktop_permission_next(unsigned *asked, bool foreground,
        desktop_device_status_t microphone, desktop_device_status_t camera)
{
    if (!foreground) return DESKTOP_DEVICE_COUNT;
    desktop_device_kind_t next = microphone == DESKTOP_DEVICE_PENDING ? DESKTOP_MICROPHONE :
        camera == DESKTOP_DEVICE_PENDING ? DESKTOP_CAMERA : DESKTOP_DEVICE_COUNT;
    if (next == DESKTOP_DEVICE_COUNT || (*asked & (1u << next))) return DESKTOP_DEVICE_COUNT;
    *asked |= 1u << next;
    return next;
}
#endif
#endif
