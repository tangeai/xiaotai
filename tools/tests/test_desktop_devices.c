#include <assert.h>
#include <stdio.h>

#include "desktop_devices.h"

static Uint64 now;
static const char *speaker_name = "Internal speaker";
static bool camera_connected, camera_cached, frame_available;
static desktop_device_status_t microphone_permission = DESKTOP_DEVICE_PENDING;
static SDL_CameraPermissionState camera_permission = SDL_CAMERA_PERMISSION_STATE_PENDING;
static unsigned audio_opened, audio_closed, camera_opened, camera_closed, received, written;
static SDL_AudioStream capture = {.id = 101}, playback = {.id = 201};
static SDL_Camera webcam = {.id = 301};
static SDL_Surface frame;

bool SDL_InitSubSystem(unsigned flags)
{
    if (flags == SDL_INIT_CAMERA) camera_cached = camera_connected;
    return flags == SDL_INIT_AUDIO || flags == SDL_INIT_CAMERA;
}
void SDL_QuitSubSystem(unsigned flags) { assert(flags == SDL_INIT_AUDIO || flags == SDL_INIT_CAMERA); }
void SDL_FlushEvents(unsigned first, unsigned last)
{
    assert(first == SDL_EVENT_CAMERA_DEVICE_ADDED && last == SDL_EVENT_CAMERA_DEVICE_DENIED);
}
Uint64 SDL_GetTicks(void) { return now; }
const char *SDL_GetError(void) { return "simulated failure"; }
void SDL_Log(const char *format, ...) { (void)format; }
void SDL_LogWarn(int category, const char *format, ...) { (void)category; (void)format; }
size_t SDL_strlcpy(char *destination, const char *source, size_t size)
{
    snprintf(destination, size, "%s", source);
    return strlen(source);
}

static uint32_t *enumerate(int *count, uint32_t id)
{
    uint32_t *ids = calloc(2, sizeof(*ids));
    assert(ids);
    *count = id ? 1 : 0;
    ids[0] = id;
    return ids;
}

SDL_AudioDeviceID *SDL_GetAudioRecordingDevices(int *count) { return enumerate(count, capture.id); }
SDL_AudioDeviceID *SDL_GetAudioPlaybackDevices(int *count) { return enumerate(count, speaker_name ? playback.id : 0); }
const char *SDL_GetAudioDeviceName(SDL_AudioDeviceID device)
{
    return device == SDL_AUDIO_DEVICE_DEFAULT_RECORDING ? "USB microphone" : speaker_name;
}
void SDL_DestroyAudioStream(SDL_AudioStream *stream)
{
    assert(stream == &capture || stream == &playback);
    ++audio_closed;
}
SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID id, const SDL_AudioSpec *spec,
                                         void *callback, void *userdata)
{
    assert(spec->freq == 8000 && spec->channels == 1 && spec->format == SDL_AUDIO_S16);
    assert(!callback && !userdata);
    if (id == SDL_AUDIO_DEVICE_DEFAULT_RECORDING) assert(microphone_permission == DESKTOP_DEVICE_DETECTED);
    else assert(id == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK && speaker_name);
    ++audio_opened;
    return id == SDL_AUDIO_DEVICE_DEFAULT_RECORDING ? &capture : &playback;
}
bool SDL_ResumeAudioStreamDevice(SDL_AudioStream *stream) { return stream == &capture || stream == &playback; }
SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *stream) { return stream->id; }
bool SDL_PutAudioStreamData(SDL_AudioStream *stream, const void *data, int length)
{
    assert(stream == &playback && data && length > 0);
    ++written;
    return true;
}
int SDL_GetAudioStreamData(SDL_AudioStream *stream, void *data, int length)
{
    assert(stream == &capture && data && length > 0);
    memset(data, 0x12, length);
    ++received;
    return length;
}
desktop_device_status_t desktop_microphone_permission(bool request)
{
    (void)request;
    return microphone_permission;
}

SDL_CameraID *SDL_GetCameras(int *count) { return enumerate(count, camera_cached ? webcam.id : 0); }
SDL_Camera *SDL_OpenCamera(SDL_CameraID id, void *spec)
{
    assert(camera_connected && id == webcam.id && !spec);
    ++camera_opened;
    return &webcam;
}
const char *SDL_GetCameraName(SDL_CameraID id) { return id == webcam.id ? "USB camera" : NULL; }
SDL_CameraPermissionState SDL_GetCameraPermissionState(SDL_Camera *camera)
{
    assert(camera == &webcam);
    return camera_permission;
}
void SDL_CloseCamera(SDL_Camera *camera) { assert(camera == &webcam); ++camera_closed; }
SDL_Surface *SDL_AcquireCameraFrame(SDL_Camera *camera, Uint64 *timestamp)
{
    assert(camera == &webcam && !timestamp);
    return frame_available ? &frame : NULL;
}
void SDL_ReleaseCameraFrame(SDL_Camera *camera, SDL_Surface *released)
{
    assert(camera == &webcam && released == &frame && frame_available);
    frame_available = false;
}

int main(void)
{
    unsigned asked = 0;
    assert(desktop_permission_next(&asked, false, DESKTOP_DEVICE_PENDING, DESKTOP_DEVICE_PENDING) == DESKTOP_DEVICE_COUNT);
    assert(!asked);
    assert(desktop_permission_next(&asked, true, DESKTOP_DEVICE_PENDING, DESKTOP_DEVICE_PENDING) == DESKTOP_MICROPHONE);
    assert(desktop_permission_next(&asked, true, DESKTOP_DEVICE_PENDING, DESKTOP_DEVICE_PENDING) == DESKTOP_DEVICE_COUNT);
    assert(desktop_permission_next(&asked, true, DESKTOP_DEVICE_DENIED, DESKTOP_DEVICE_PENDING) == DESKTOP_CAMERA);
    assert(desktop_permission_next(&asked, true, DESKTOP_DEVICE_DENIED, DESKTOP_DEVICE_PENDING) == DESKTOP_DEVICE_COUNT);
    asked = 0;
    assert(desktop_permission_next(&asked, true, DESKTOP_DEVICE_DETECTED, DESKTOP_DEVICE_DENIED) == DESKTOP_DEVICE_COUNT);
    assert(desktop_permission_next(&asked, true, DESKTOP_DEVICE_DETECTED, DESKTOP_DEVICE_PENDING) == DESKTOP_CAMERA);
    desktop_devices_t devices;
    desktop_devices_init(&devices);
    assert(devices.info[DESKTOP_CAMERA].status == DESKTOP_DEVICE_MISSING && !devices.info[DESKTOP_CAMERA].count);
    assert(devices.info[DESKTOP_MICROPHONE].status == DESKTOP_DEVICE_PENDING);
    assert(devices.info[DESKTOP_SPEAKER].status == DESKTOP_DEVICE_DETECTED);
    assert(!audio_opened && !camera_opened);

    speaker_name = "USB headset";
    now = 1100;
    desktop_devices_update(&devices);
    assert(!strcmp(devices.info[DESKTOP_SPEAKER].name, speaker_name));
    desktop_devices_toggle(&devices, DESKTOP_SPEAKER);
    assert(devices.info[DESKTOP_SPEAKER].status == DESKTOP_DEVICE_OPEN && written == 1);

    speaker_name = NULL;
    desktop_devices_event(&devices, &(SDL_Event){.type = SDL_EVENT_AUDIO_DEVICE_REMOVED,
        .adevice.which = playback.id});
    assert(devices.info[DESKTOP_SPEAKER].status == DESKTOP_DEVICE_MISSING && !devices.playback);
    speaker_name = "USB headset";
    desktop_devices_event(&devices, &(SDL_Event){.type = SDL_EVENT_AUDIO_DEVICE_ADDED});
    assert(devices.info[DESKTOP_SPEAKER].status == DESKTOP_DEVICE_OPEN && written == 1);

    desktop_devices_toggle(&devices, DESKTOP_MICROPHONE);
    microphone_permission = DESKTOP_DEVICE_DENIED;
    desktop_devices_event(&devices, &(SDL_Event){.type = SDL_EVENT_USER});
    assert(devices.info[DESKTOP_MICROPHONE].status == DESKTOP_DEVICE_DENIED && !devices.capture);
    desktop_devices_update(&devices);
    assert(!received);
    microphone_permission = DESKTOP_DEVICE_DETECTED;
    desktop_devices_event(&devices, &(SDL_Event){.type = SDL_EVENT_WINDOW_FOCUS_GAINED});
    desktop_devices_update(&devices);
    assert(devices.info[DESKTOP_MICROPHONE].status == DESKTOP_DEVICE_OPEN && received == 1);
    assert(devices.last_sound_ms==now && now>0);

    camera_connected = true;
    desktop_devices_update(&devices);
    assert(devices.info[DESKTOP_CAMERA].status == DESKTOP_DEVICE_MISSING);
    desktop_devices_rescan(&devices);
    assert(devices.info[DESKTOP_CAMERA].status == DESKTOP_DEVICE_DETECTED && camera_opened == 0);
    desktop_devices_toggle(&devices, DESKTOP_CAMERA);
    assert(devices.info[DESKTOP_CAMERA].status == DESKTOP_DEVICE_PENDING);
    camera_permission = SDL_CAMERA_PERMISSION_STATE_DENIED;
    desktop_devices_event(&devices, &(SDL_Event){.type = SDL_EVENT_CAMERA_DEVICE_DENIED});
    assert(devices.info[DESKTOP_CAMERA].status == DESKTOP_DEVICE_DENIED && !devices.camera);
    assert(camera_opened == 1 && camera_closed == 1);
    camera_permission = SDL_CAMERA_PERMISSION_STATE_APPROVED;
    desktop_devices_toggle(&devices, DESKTOP_CAMERA);
    assert(devices.info[DESKTOP_CAMERA].status == DESKTOP_DEVICE_STARTING);
    frame_available = true;
    desktop_devices_update(&devices);
    assert(devices.info[DESKTOP_CAMERA].status == DESKTOP_DEVICE_OPEN);
    camera_connected = false;
    desktop_devices_rescan(&devices);
    assert(devices.info[DESKTOP_CAMERA].status == DESKTOP_DEVICE_MISSING && !devices.camera);

    desktop_devices_close(&devices);
    assert(audio_opened == audio_closed && camera_opened == camera_closed);
    puts("Desktop adapter: missing devices, default changes, permissions, hotplug and close");
}
