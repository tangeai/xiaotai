#ifndef TEST_DESKTOP_SDL_H
#define TEST_DESKTOP_SDL_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t SDL_AudioDeviceID;
typedef uint32_t SDL_CameraID;
typedef uint64_t Uint64;
typedef int16_t Sint16;
typedef struct { int format, channels, freq; } SDL_AudioSpec;
typedef struct { SDL_AudioDeviceID id; } SDL_AudioStream;
typedef struct { SDL_CameraID id; } SDL_Camera;
typedef struct { unsigned used; } SDL_Surface;
typedef enum {
    SDL_CAMERA_PERMISSION_STATE_DENIED = -1,
    SDL_CAMERA_PERMISSION_STATE_PENDING,
    SDL_CAMERA_PERMISSION_STATE_APPROVED,
} SDL_CameraPermissionState;
typedef struct {
    unsigned type;
    struct { SDL_AudioDeviceID which; bool recording; } adevice;
} SDL_Event;
enum {
    SDL_INIT_AUDIO, SDL_INIT_CAMERA,
    SDL_AUDIO_S16, SDL_AUDIO_DEVICE_DEFAULT_RECORDING, SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
    SDL_EVENT_AUDIO_DEVICE_REMOVED, SDL_EVENT_AUDIO_DEVICE_ADDED, SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED,
    SDL_EVENT_CAMERA_DEVICE_ADDED, SDL_EVENT_CAMERA_DEVICE_REMOVED, SDL_EVENT_CAMERA_DEVICE_APPROVED,
    SDL_EVENT_CAMERA_DEVICE_DENIED, SDL_EVENT_USER, SDL_EVENT_WINDOW_FOCUS_GAINED,
    SDL_LOG_CATEGORY_AUDIO, SDL_LOG_CATEGORY_APPLICATION,
};

#define SDL_arraysize(array) (sizeof(array) / sizeof((array)[0]))
#define SDL_sinf sinf
#define SDL_strcmp strcmp
#define SDL_free free

bool SDL_InitSubSystem(unsigned flags);
void SDL_QuitSubSystem(unsigned flags);
void SDL_FlushEvents(unsigned first, unsigned last);
SDL_AudioDeviceID *SDL_GetAudioRecordingDevices(int *count);
SDL_AudioDeviceID *SDL_GetAudioPlaybackDevices(int *count);
const char *SDL_GetAudioDeviceName(SDL_AudioDeviceID device);
void SDL_DestroyAudioStream(SDL_AudioStream *stream);
SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID id, const SDL_AudioSpec *spec,
                                         void *callback, void *userdata);
bool SDL_ResumeAudioStreamDevice(SDL_AudioStream *stream);
SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *stream);
bool SDL_PutAudioStreamData(SDL_AudioStream *stream, const void *data, int length);
int SDL_GetAudioStreamData(SDL_AudioStream *stream, void *data, int length);
SDL_CameraID *SDL_GetCameras(int *count);
SDL_Camera *SDL_OpenCamera(SDL_CameraID id, void *spec);
const char *SDL_GetCameraName(SDL_CameraID id);
SDL_CameraPermissionState SDL_GetCameraPermissionState(SDL_Camera *camera);
void SDL_CloseCamera(SDL_Camera *camera);
SDL_Surface *SDL_AcquireCameraFrame(SDL_Camera *camera, Uint64 *timestamp);
void SDL_ReleaseCameraFrame(SDL_Camera *camera, SDL_Surface *frame);
size_t SDL_strlcpy(char *destination, const char *source, size_t size);
size_t SDL_strlen(const char *str);
char *SDL_strdup(const char *str);
int SDL_snprintf(char *text, size_t maxlen, const char *fmt, ...);
int SDL_asprintf(char **strp, const char *fmt, ...);
uint32_t SDL_rand_bits(void);
char *SDL_GetPrefPath(const char *org, const char *app);
typedef enum { SDL_PATHTYPE_NONE, SDL_PATHTYPE_FILE, SDL_PATHTYPE_DIRECTORY } SDL_PathType;
typedef struct { SDL_PathType type; uint64_t size; } SDL_PathInfo;
bool SDL_GetPathInfo(const char *path, SDL_PathInfo *info);
void *SDL_LoadFile(const char *file, size_t *datasize);
bool SDL_SaveFile(const char *file, const void *data, size_t datasize);
bool SDL_RenamePath(const char *oldpath, const char *newpath);
bool SDL_RemovePath(const char *path);
Uint64 SDL_GetTicks(void);
const char *SDL_GetError(void);
void SDL_Log(const char *format, ...);
void SDL_LogWarn(int category, const char *format, ...);

#endif
