#include "xiaotai_log.h"
#include "desktop_devices.h"

static const SDL_AudioSpec voice_format = {SDL_AUDIO_S16, 1, 8000};
enum { AUDIO_POLL_INTERVAL_MS = 1000 };

const char *desktop_device_status_name(desktop_device_status_t status)
{
    switch (status) {
    case DESKTOP_DEVICE_MISSING: return "Missing";
    case DESKTOP_DEVICE_DETECTED: return "Detected";
    case DESKTOP_DEVICE_PENDING: return "Waiting";
    case DESKTOP_DEVICE_DENIED: return "Denied";
    case DESKTOP_DEVICE_STARTING: return "Waiting for frame";
    case DESKTOP_DEVICE_OPEN: return "Open";
    case DESKTOP_DEVICE_FAILED: return "Unavailable";
    }
    return "Unknown";
}

static void close_audio(SDL_AudioStream **stream)
{
    if (*stream) SDL_DestroyAudioStream(*stream);
    *stream = NULL;
}

static void close_camera(desktop_devices_t *devices)
{
    if (devices->camera) SDL_CloseCamera(devices->camera);
    devices->camera = NULL;
    devices->camera_id = 0;
    devices->camera_has_frame = false;
}

static void status_changed(desktop_devices_t *devices, desktop_device_kind_t kind,
                           const desktop_device_info_t *info)
{
    desktop_device_info_t *old = &devices->info[kind];
    if (old->status == info->status && old->count == info->count &&
        SDL_strcmp(old->name, info->name) == 0) return;
    *old = *info;
    if (info->status == DESKTOP_DEVICE_FAILED || info->status == DESKTOP_DEVICE_DENIED ||
        (info->status == DESKTOP_DEVICE_MISSING && devices->requested[kind]))
        xiaotai_log(LOG_WARNING_EVENT, XT_MEDIA, "%s open failed status=%s",
                    kind == DESKTOP_CAMERA ? "camera" : kind == DESKTOP_MICROPHONE ? "microphone" : "speaker",
                    desktop_device_status_name(info->status));
}

static void refresh_audio(desktop_devices_t *devices, desktop_device_kind_t kind, bool retry)
{
    const bool recording = kind == DESKTOP_MICROPHONE;
    const SDL_AudioDeviceID default_id = recording ? SDL_AUDIO_DEVICE_DEFAULT_RECORDING
                                                 : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    SDL_AudioStream **stream = recording ? &devices->capture : &devices->playback;
    desktop_device_info_t next = {0};
    if (!devices->audio_initialized) {
        next.status = DESKTOP_DEVICE_FAILED;
        status_changed(devices, kind, &next);
        return;
    }
    SDL_AudioDeviceID *ids = recording ? SDL_GetAudioRecordingDevices(&next.count)
                                      : SDL_GetAudioPlaybackDevices(&next.count);
    const char *name = SDL_GetAudioDeviceName(default_id);
    if (!ids || !next.count || !name) {
        next.status = ids ? DESKTOP_DEVICE_MISSING : DESKTOP_DEVICE_FAILED;
        close_audio(stream);
    } else {
        SDL_strlcpy(next.name, name, sizeof(next.name));
        next.status = DESKTOP_DEVICE_DETECTED;
#if defined(__APPLE__)
        if (recording) next.status = desktop_microphone_permission(false);
#endif
        if (next.status != DESKTOP_DEVICE_DETECTED) {
            close_audio(stream);
        } else if (devices->requested[kind]) {
            if (!*stream && retry) {
                *stream = SDL_OpenAudioDeviceStream(default_id, &voice_format, NULL, NULL);
                if (*stream && !SDL_ResumeAudioStreamDevice(*stream)) close_audio(stream);
            }
            next.status = *stream ? DESKTOP_DEVICE_OPEN : DESKTOP_DEVICE_FAILED;
        }
    }
    SDL_free(ids);
    status_changed(devices, kind, &next);
}

static void refresh_camera(desktop_devices_t *devices, bool retry)
{
    desktop_device_info_t next = {0};
    SDL_CameraID *ids = devices->camera_initialized ? SDL_GetCameras(&next.count) : NULL;
    if (!ids || !next.count) {
        next.status = ids ? DESKTOP_DEVICE_MISSING : DESKTOP_DEVICE_FAILED;
        close_camera(devices);
    } else {
        bool connected = false;
        for (int index = 0; index < next.count; ++index)
            connected |= ids[index] == devices->camera_id;
        if (!connected) close_camera(devices);
        if (!devices->camera && devices->requested[DESKTOP_CAMERA] &&
            devices->denied_camera != ids[0] && retry) {
            devices->camera = SDL_OpenCamera(ids[0], NULL);
            if (devices->camera) devices->camera_id = ids[0];
        }
        const char *name = SDL_GetCameraName(devices->camera ? devices->camera_id : ids[0]);
        if (name) SDL_strlcpy(next.name, name, sizeof(next.name));
        next.status = devices->requested[DESKTOP_CAMERA] ? DESKTOP_DEVICE_FAILED : DESKTOP_DEVICE_DETECTED;
        if (devices->denied_camera == ids[0]) next.status = DESKTOP_DEVICE_DENIED;
        if (devices->camera) {
            switch (SDL_GetCameraPermissionState(devices->camera)) {
            case SDL_CAMERA_PERMISSION_STATE_PENDING: next.status = DESKTOP_DEVICE_PENDING; break;
            case SDL_CAMERA_PERMISSION_STATE_APPROVED:
                next.status = devices->camera_has_frame ? DESKTOP_DEVICE_OPEN : DESKTOP_DEVICE_STARTING;
                break;
            case SDL_CAMERA_PERMISSION_STATE_DENIED:
                next.status = DESKTOP_DEVICE_DENIED;
                devices->denied_camera = devices->camera_id;
                devices->requested[DESKTOP_CAMERA] = false;
                close_camera(devices);
                break;
            }
        }
    }
    SDL_free(ids);
    status_changed(devices, DESKTOP_CAMERA, &next);
}

void desktop_devices_init(desktop_devices_t *devices)
{
    *devices = (desktop_devices_t){0};
    devices->audio_initialized = SDL_InitSubSystem(SDL_INIT_AUDIO);
    devices->camera_initialized = SDL_InitSubSystem(SDL_INIT_CAMERA);
    refresh_audio(devices, DESKTOP_MICROPHONE, false);
    refresh_audio(devices, DESKTOP_SPEAKER, false);
    refresh_camera(devices, false);
    devices->next_audio_poll = SDL_GetTicks() + AUDIO_POLL_INTERVAL_MS;
}

void desktop_devices_event(desktop_devices_t *devices, const SDL_Event *event)
{
    switch (event->type) {
    case SDL_EVENT_AUDIO_DEVICE_REMOVED: {
        SDL_AudioStream **stream = event->adevice.recording ? &devices->capture : &devices->playback;
        if (*stream && event->adevice.which == SDL_GetAudioStreamDevice(*stream)) close_audio(stream);
    }
        /* A physical device may disappear without closing the default logical stream. */
        /* fall through */
    case SDL_EVENT_AUDIO_DEVICE_ADDED:
    case SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED:
        refresh_audio(devices, event->adevice.recording ? DESKTOP_MICROPHONE : DESKTOP_SPEAKER, true);
        break;
    case SDL_EVENT_CAMERA_DEVICE_ADDED:
    case SDL_EVENT_CAMERA_DEVICE_REMOVED:
        refresh_camera(devices, true);
        break;
    case SDL_EVENT_CAMERA_DEVICE_APPROVED:
    case SDL_EVENT_CAMERA_DEVICE_DENIED:
        refresh_camera(devices, false);
        break;
    case SDL_EVENT_USER:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        refresh_audio(devices, DESKTOP_MICROPHONE, true);
        refresh_audio(devices, DESKTOP_SPEAKER, true);
        break;
    }
}

void desktop_devices_toggle(desktop_devices_t *devices, desktop_device_kind_t kind)
{
    devices->requested[kind] = !devices->requested[kind];
    if (kind == DESKTOP_CAMERA) {
        if (!devices->requested[kind]) close_camera(devices);
        else devices->denied_camera = 0;
        refresh_camera(devices, true);
        return;
    }
    const bool recording = kind == DESKTOP_MICROPHONE;
    if (!devices->requested[kind]) close_audio(recording ? &devices->capture : &devices->playback);
#if defined(__APPLE__)
    else if (recording && devices->info[kind].count) (void)desktop_microphone_permission(true);
#endif
    refresh_audio(devices, kind, true);
    if (recording) {
        devices->captured_bytes = 0;
    } else if (devices->playback) {
        /* Play a short local test signal only after a user requests a speaker check. */
        Sint16 pcm[800];
        for (unsigned i = 0; i < SDL_arraysize(pcm); ++i)
            pcm[i] = (Sint16)(SDL_sinf((float)i * 0.3455752f) * (800.0f - i) * 4.0f);
        if (!SDL_PutAudioStreamData(devices->playback, pcm, sizeof(pcm))) {
            close_audio(&devices->playback);
            refresh_audio(devices, kind, false);
        }
    }
}

void desktop_devices_rescan(desktop_devices_t *devices)
{
    refresh_audio(devices, DESKTOP_MICROPHONE, true);
    refresh_audio(devices, DESKTOP_SPEAKER, true);
    close_camera(devices);
    devices->requested[DESKTOP_CAMERA] = false;
    devices->denied_camera = 0;
    if (devices->camera_initialized) SDL_QuitSubSystem(SDL_INIT_CAMERA);
    SDL_FlushEvents(SDL_EVENT_CAMERA_DEVICE_ADDED, SDL_EVENT_CAMERA_DEVICE_DENIED);
    devices->camera_initialized = SDL_InitSubSystem(SDL_INIT_CAMERA);
    refresh_camera(devices, false);
}

void desktop_devices_update(desktop_devices_t *devices)
{
    const Uint64 now = SDL_GetTicks();
    if (now >= devices->next_audio_poll) {
        const bool permission_changed = devices->requested[DESKTOP_MICROPHONE] &&
            devices->info[DESKTOP_MICROPHONE].status == DESKTOP_DEVICE_PENDING;
        refresh_audio(devices, DESKTOP_MICROPHONE, permission_changed);
        refresh_audio(devices, DESKTOP_SPEAKER, false);
        devices->next_audio_poll = now + AUDIO_POLL_INTERVAL_MS;
    }
    if (devices->capture) {
        Sint16 samples[320];
        const int bytes = SDL_GetAudioStreamData(devices->capture, samples, sizeof(samples));
        if (bytes > 0) {
            devices->captured_bytes += (Uint64)bytes;
            unsigned magnitude = 0;
            int count = bytes / (int)sizeof(samples[0]);
            for (int i=0; i<count; ++i)
                magnitude += (unsigned)(samples[i]<0 ? -samples[i] : samples[i]);
            if (count >= 80) {
                devices->level = magnitude / (unsigned)count;
                if (devices->level > devices->peak) devices->peak = devices->level;
                if (devices->level > (devices->threshold ? devices->threshold : 900U))
                    devices->last_sound_ms = now;
            }
        }
        else if (bytes < 0) {
            close_audio(&devices->capture);
            refresh_audio(devices, DESKTOP_MICROPHONE, false);
        }
    }
    if (devices->camera) {
        SDL_Surface *frame = SDL_AcquireCameraFrame(devices->camera, NULL);
        if (frame) {
            SDL_ReleaseCameraFrame(devices->camera, frame);
            if (!devices->camera_has_frame) {
                devices->camera_has_frame = true;
                refresh_camera(devices, false);
            }
        }
    }
}

void desktop_devices_close(desktop_devices_t *devices)
{
    close_audio(&devices->capture);
    close_audio(&devices->playback);
    close_camera(devices);
    if (devices->audio_initialized) SDL_QuitSubSystem(SDL_INIT_AUDIO);
    if (devices->camera_initialized) SDL_QuitSubSystem(SDL_INIT_CAMERA);
}
