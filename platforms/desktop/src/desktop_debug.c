#include "desktop_debug.h"
#include <string.h>
#include <stdio.h>
#ifndef _WIN32
#include <unistd.h>
#include <fcntl.h>
#endif

/* Debug captures are opt-in, bounded to one session and never copied to logs.
 * The SDK callback only copies into preallocated storage. File I/O is on the UI thread. */
enum { TRACE, AUDIO, VIDEO, DOWN, SNAP, RECORDERS };
typedef struct {
    Uint8 *data;
    size_t cap, used;
    unsigned frames;
    bool armed;
} recorder_t;
static recorder_t rec[RECORDERS];
static SDL_SpinLock guard;
static Uint32 session;
static bool video_tx, video_rx;
static Uint64 epoch;
static bool wide, enabled = true, paused, sdk, levels;
static int sdk_level = -1;
static unsigned packets[DBG_KINDS];
static const char *names[] = {"audio-trace", "audio-capture", "video-capture", "downlink-capture",
                              "camera-snapshot"};

static void erase(recorder_t *r)
{
    if (r->data) {
        SDL_memset(r->data, 0, r->used);
        SDL_free(r->data);
    }
    *r = (recorder_t){0};
}

void desktop_debug_packet(int kind, unsigned codec, const void *data, unsigned bytes)
{
    if (kind < 0 || kind >= DBG_KINDS || !data || !bytes) return;
    SDL_LockSpinlock(&guard);
    if (enabled) ++packets[kind];
    for (unsigned i = 0; i < SNAP; i++) {
        recorder_t *r = &rec[i];
        if (!session || !r->armed || (i <= AUDIO ? kind > DBG_AUDIO_RX : kind != (i == DOWN ? DBG_VIDEO_RX : DBG_VIDEO_TX)))
            continue;
        /* LE32 timestamp, direction, codec, payload size. Trace omits payload. */
        Uint32 header[] = {SDL_Swap32LE((Uint32)SDL_GetTicks()), SDL_Swap32LE(kind), SDL_Swap32LE(codec),
                           SDL_Swap32LE(bytes)};
        size_t payload = i == TRACE ? 0 : bytes;
        if (sizeof(header) + payload > r->cap - r->used) {
            r->armed = false;
            continue;
        }
        memcpy(r->data + r->used, header, sizeof(header));
        r->used += sizeof(header);
        if (payload) memcpy(r->data + r->used, data, payload);
        r->used += payload;
        ++r->frames;
    }
    SDL_UnlockSpinlock(&guard);
}

/* The UI owns the snapshot slot. Capture a single BMP, never a camera loop. */
bool desktop_debug_snapshot(SDL_Surface *frame, bool native)
{
    if (!frame || frame->w < 1 || frame->h < 1 || frame->w > 4096 || frame->h > 4096) return false;
    SDL_Surface *rgb = SDL_ConvertSurface(frame, SDL_PIXELFORMAT_RGB24);
    if (!rgb) return false;
    if (!native && rgb->w > 640) {
        SDL_Surface *small = SDL_ScaleSurface(rgb, 640, SDL_max(1, 640 * rgb->h / rgb->w), SDL_SCALEMODE_LINEAR);
        SDL_DestroySurface(rgb);
        if (!small) return false;
        rgb = small;
    }
    size_t cap = 1024 + ((size_t)rgb->w * 3 + 4) * rgb->h;
    Uint8 *data = SDL_malloc(cap);
    SDL_IOStream *stream = data ? SDL_IOFromMem(data, cap) : NULL;
    bool ok = stream && SDL_SaveBMP_IO(rgb, stream, false);
    Sint64 length = ok ? SDL_TellIO(stream) : 0;
    if (stream) SDL_CloseIO(stream);
    SDL_DestroySurface(rgb);
    if (length <= 0 || (size_t)length > cap) {
        SDL_free(data);
        return false;
    }
    SDL_LockSpinlock(&guard);
    recorder_t old = rec[SNAP];
    rec[SNAP] = (recorder_t){.data = data, .used = (size_t)length, .cap = cap, .frames = 1};
    SDL_UnlockSpinlock(&guard);
    erase(&old);
    return true;
}

static void disarm_locked(void)
{
    ++epoch;
    session = 0;
    video_tx = video_rx = false;
    paused = false;
    for (unsigned i = 0; i < RECORDERS; i++) rec[i].armed = false;
}

void desktop_debug_video(bool tx, bool rx)
{
    SDL_LockSpinlock(&guard);
    if (tx != video_tx || rx != video_rx) ++epoch;
    video_tx = tx;
    video_rx = rx;
    if (!tx) rec[VIDEO].armed = false;
    if (!rx) rec[DOWN].armed = false;
    SDL_UnlockSpinlock(&guard);
}

void desktop_debug_begin(Uint32 generation)
{
    if (!generation) return;
    SDL_LockSpinlock(&guard);
    if (session && session != generation) disarm_locked();
    ++epoch;
    session = generation;
    SDL_UnlockSpinlock(&guard);
}

void desktop_debug_finish(Uint32 generation)
{
    SDL_LockSpinlock(&guard);
    if (generation && session == generation) disarm_locked();
    SDL_UnlockSpinlock(&guard);
}

void desktop_debug_end(void)
{
    SDL_LockSpinlock(&guard);
    disarm_locked();
    SDL_UnlockSpinlock(&guard);
}

void desktop_debug_reset(void)
{
    desktop_debug_end();
    for (unsigned i = 0; i < RECORDERS; i++)
        erase(&rec[i]);
    wide = false;
    enabled = true;
    sdk_level = -1;
    memset(packets, 0, sizeof(packets));
}

bool desktop_debug_wide(void)
{
    SDL_LockSpinlock(&guard);
    bool value = wide;
    SDL_UnlockSpinlock(&guard);
    return value;
}

bool desktop_debug_paused(void)
{
    SDL_LockSpinlock(&guard);
    bool value = paused;
    SDL_UnlockSpinlock(&guard);
    return value;
}

void desktop_debug_sdk(bool loaded, bool supported)
{
    SDL_LockSpinlock(&guard);
    sdk = loaded;
    levels = supported;
    SDL_UnlockSpinlock(&guard);
}

int desktop_debug_log_level(void)
{
    SDL_LockSpinlock(&guard);
    int value = sdk_level;
    SDL_UnlockSpinlock(&guard);
    return value;
}

static const char *dump(recorder_t *r, const char *name, char *out, size_t size)
{
    if (r->armed || !r->used) return "stop capture first or no data";
    char *root = SDL_GetPrefPath("Tange", "XiaoTai Desktop");
    char path[4096], file[96];
    SDL_snprintf(file, sizeof(file), "%s-%llu.%s", name, (unsigned long long)SDL_GetTicksNS(),
                 r == &rec[SNAP] ? "bmp" : "bin");
    if (!root || SDL_snprintf(path, sizeof(path), "%s%s", root, file) >= (int)sizeof(path)) {
        SDL_free(root);
        return "capture path unavailable";
    }
    SDL_free(root);
#ifdef _WIN32
    wchar_t *wide_path = (wchar_t *)SDL_iconv_string("UTF-16LE", "UTF-8", path, strlen(path) + 1);
    FILE *fp = wide_path ? _wfopen(wide_path, L"wbx") : NULL;
    SDL_free(wide_path);
#else
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
    FILE *fp = fd < 0 ? NULL : fdopen(fd, "wb");
    if (fd >= 0 && !fp) {
        close(fd);
        remove(path);
    }
#endif
    if (!fp) return "capture open failed";
    bool ok = fwrite(r->data, 1, r->used, fp) == r->used;
    if (fclose(fp) != 0 || !ok) {
        SDL_RemovePath(path);
        return "capture write failed";
    }
    SDL_snprintf(out, size, "Saved in app preferences\n%s", file);
    return out;
}

static const char *control(const char *name, const char *arg, bool busy, bool device_video, char *out, size_t size)
{
    if (!strcmp(name, "sdk-version")) return sdk ? "v2.6.3" : "not loaded";
    if (!strcmp(name, "sdk-level")) {
        if (!sdk || !levels) return "TiRTC log control unavailable";
        if (!*arg || strspn(arg, "0123456789") != strlen(arg) || strlen(arg) > 2 || SDL_atoi(arg) > 17)
            return "log-level tirtc 0..17";
        sdk_level = SDL_atoi(arg);
        return "requested";
    }
    if (!strcmp(name, "media-diag")) {
        if (!strcmp(arg, "reset"))
            memset(packets, 0, sizeof(packets));
        else if (!strcmp(arg, "on"))
            enabled = true;
        else if (!strcmp(arg, "off"))
            enabled = false;
        else if (*arg && strcmp(arg, "show"))
            return "media-diag on/off/show/reset";
        SDL_snprintf(out, size, "media=%s packets tx/rx\naudio=%u/%u\nvideo=%u/%u", enabled ? "on" : "off",
                     packets[0], packets[1], packets[2], packets[3]);
        return out;
    }
    if (!strcmp(name, "call-wideband")) {
        if (*arg) {
            if (busy) return "requires idle";
            if (strcmp(arg, "on") && strcmp(arg, "off")) return "call-wideband on/off";
            wide = !strcmp(arg, "on");
        }
        return wide ? "on, negotiate stream 12" : "off, stream 10";
    }
    if (!strcmp(name, "video-submit")) {
        if (!strcmp(arg, "pause") || !strcmp(arg, "resume")) {
            if (!device_video) return "requires active device video";
            paused = !strcmp(arg, "pause");
        } else if (*arg && strcmp(arg, "show"))
            return "video-submit pause/resume/show";
        return paused ? "paused" : "enabled";
    }
    for (int i = 0; i < RECORDERS; i++) {
        if (strcmp(name, names[i])) continue;
        recorder_t *r = &rec[i];
        if (!strcmp(arg, "stop"))
            r->armed = false;
        else if (!strcmp(arg, "clear")) {
            recorder_t old = *r;
            *r = (recorder_t){0};
            SDL_UnlockSpinlock(&guard);
            erase(&old);
            SDL_LockSpinlock(&guard);
            return "cleared";
        } else if (!strcmp(arg, "dump")) {
            if (r->armed) return "stop capture first";
            SDL_UnlockSpinlock(&guard);
            const char *result = dump(r, name, out, size);
            SDL_LockSpinlock(&guard);
            return result;
        } else if (i != SNAP && !strcmp(arg, i <= AUDIO ? "arm" : "start")) {
            if (i <= AUDIO && (busy || session)) return "arm while idle";
            if (i > AUDIO && (!session || !busy || !(i == VIDEO ? video_tx : video_rx))) return "requires active video";
            const Uint64 expected = epoch;
            if (r->data) return "clear previous capture first";
            size_t cap = i == TRACE ? 65536 : 4194304;
            SDL_UnlockSpinlock(&guard);
            Uint8 *mem = SDL_malloc(cap);
            SDL_LockSpinlock(&guard);
            if (!mem) return "allocation failed";
            if (epoch != expected || r->data) {
                SDL_UnlockSpinlock(&guard);
                SDL_free(mem);
                SDL_LockSpinlock(&guard);
                return "session changed";
            }
            *r = (recorder_t){.data = mem, .cap = cap, .armed = true};
        } else if (strcmp(arg, "status"))
            return "use arm/start/capture, stop, status, dump or clear";
        SDL_snprintf(out, size, "%s armed=%d\nframes=%u bytes=%u", name, r->armed, r->frames, (unsigned)r->used);
        return out;
    }
    return NULL;
}

const char *desktop_debug_command(const char *name, const char *arg, bool busy, bool device_video, char *out,
                                  size_t size)
{
    SDL_LockSpinlock(&guard);
    const char *result = control(name, arg, busy, device_video, out, size);
    SDL_UnlockSpinlock(&guard);
    return result;
}
