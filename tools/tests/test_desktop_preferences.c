#undef NDEBUG
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <SDL3/SDL.h>
#include "desktop_preferences.h"

size_t SDL_strlcpy(char *dst, const char *src, size_t size)
{
    size_t len = strlen(src);
    if (size) {
        size_t copy = len >= size ? size - 1 : len;
        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return len;
}
size_t SDL_strlen(const char *str) { return strlen(str); }
char *SDL_strdup(const char *str) { return strdup(str); }
int SDL_snprintf(char *text, size_t maxlen, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(text, maxlen, fmt, ap);
    va_end(ap);
    return n;
}
int SDL_asprintf(char **strp, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return -1; }
    *strp = malloc((size_t)n + 1);
    if (!*strp) { va_end(ap2); return -1; }
    vsnprintf(*strp, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return n;
}
uint32_t SDL_rand_bits(void) { static uint32_t s = 12345; s = s * 1103515245U + 12345U; return s; }
char *SDL_GetPrefPath(const char *org, const char *app) { (void)org; (void)app; return strdup("./"); }
bool SDL_GetPathInfo(const char *path, SDL_PathInfo *info)
{
    struct stat st;
    if (stat(path, &st) != 0) return false;
    if (info) {
        info->type = S_ISREG(st.st_mode) ? SDL_PATHTYPE_FILE :
                     S_ISDIR(st.st_mode) ? SDL_PATHTYPE_DIRECTORY : SDL_PATHTYPE_NONE;
        info->size = (uint64_t)st.st_size;
    }
    return true;
}
void *SDL_LoadFile(const char *file, size_t *datasize)
{
    FILE *fp = fopen(file, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 0) { fclose(fp); return NULL; }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[rd] = '\0';
    if (datasize) *datasize = rd;
    return buf;
}
bool SDL_SaveFile(const char *file, const void *data, size_t datasize)
{
    FILE *fp = fopen(file, "wb");
    if (!fp) return false;
    size_t wr = fwrite(data, 1, datasize, fp);
    return fclose(fp) == 0 && wr == datasize;
}
bool SDL_RenamePath(const char *oldpath, const char *newpath) { return rename(oldpath, newpath) == 0; }
bool SDL_RemovePath(const char *path) { return unlink(path) == 0; }

int main(void)
{
    desktop_preferences_t prefs;
    desktop_preferences_defaults(&prefs);
    assert(prefs.volume == 7 && prefs.mic_sensitivity == 4 &&
           !prefs.speaker_muted && !prefs.mic_muted &&
           prefs.auto_sleep_index == 1 && !prefs.response_tone &&
           prefs.emoji_index == 0 &&
           strcmp(prefs.endpoint, DESKTOP_DEFAULT_ENDPOINT) == 0);

    for (int i = 0; i < 20; ++i) desktop_preferences_step_volume(&prefs, 1);
    assert(prefs.volume == 10 && !desktop_preferences_step_volume(&prefs, 1));
    for (int i = 0; i < 20; ++i) desktop_preferences_step_volume(&prefs, -1);
    assert(prefs.volume == 0 && !desktop_preferences_step_volume(&prefs, -1));

    for (int i = 0; i < 10; ++i) desktop_preferences_step_mic_sensitivity(&prefs, 1);
    assert(prefs.mic_sensitivity == 5 && !desktop_preferences_step_mic_sensitivity(&prefs, 1));
    for (int i = 0; i < 10; ++i) desktop_preferences_step_mic_sensitivity(&prefs, -1);
    assert(prefs.mic_sensitivity == 1 && !desktop_preferences_step_mic_sensitivity(&prefs, -1));

    assert(!desktop_preferences_set_endpoint(&prefs, "http://ep-open.tangeopen.com"));
    assert(!desktop_preferences_set_endpoint(&prefs, "https://"));
    assert(!desktop_preferences_set_endpoint(&prefs, "https://bad host/path"));
    assert(desktop_preferences_set_endpoint(&prefs, "https://custom.example.com"));

    desktop_preferences_store_t store;
    desktop_preferences_store_open(&store, ".");
    store.current.volume = 9;
    store.current.mic_sensitivity = 2;
    store.current.speaker_muted = true;
    store.current.mic_muted = true;
    store.current.auto_sleep_index = 4;
    store.current.response_tone = true;
    store.current.emoji_index = 12;
    assert(!desktop_preferences_set_endpoint(&store.current,"https://example.com/?token=a"));
    assert(!desktop_preferences_set_endpoint(&store.current,"https://user@example.com"));
    strcpy(store.current.ntp,"time.example.com");
    assert(desktop_preferences_set_endpoint(&store.current, "https://ep.test.local"));
    assert(desktop_preferences_store_save(&store));
    assert(store.save_status == DESKTOP_PREF_SAVE_SAVED);
    desktop_preferences_store_close(&store);

    desktop_preferences_store_open(&store, ".");
    assert(store.current.volume == 9 && store.current.mic_sensitivity == 2 &&
           store.current.speaker_muted && store.current.mic_muted &&
           store.current.auto_sleep_index == 4 && store.current.response_tone &&
           store.current.emoji_index == 12 &&
           strcmp(store.current.endpoint, "https://ep.test.local") == 0);
    assert(!strcmp(store.current.ntp,"time.example.com"));

    char *saved_path = store.path;
    store.path = SDL_strdup("nonexistent_dir_xyz/preferences.cfg");
    store.current.volume = 3;
    assert(!desktop_preferences_store_save(&store));
    assert(store.save_status == DESKTOP_PREF_SAVE_FAILED);
    SDL_free(store.path);
    store.path = saved_path;
    assert(desktop_preferences_store_load(&store));
    assert(store.current.volume == 9);

    assert(desktop_preferences_store_begin_reset(&store));
    assert(!desktop_preferences_store_save(&store));
    assert(store.save_status == DESKTOP_PREF_SAVE_FAILED);
    assert(desktop_preferences_store_clear(&store));
    desktop_preferences_store_end_reset(&store);
    assert(store.current.volume == 7 && store.current.mic_sensitivity == 4 &&
           strcmp(store.current.endpoint, DESKTOP_DEFAULT_ENDPOINT) == 0);

    static const char legacy[] = "version=1\nvolume=2\nmic_sensitivity=3\nspeaker_muted=1\n"
        "mic_muted=1\nauto_sleep_index=1\nresponse_tone=0\nemoji_index=0\nendpoint=https://old.invalid/?x=1\n";
    assert(SDL_SaveFile(store.path, legacy, sizeof(legacy) - 1));
    assert(desktop_preferences_store_load(&store));
    assert(store.current.mic_muted && store.current.speaker_muted && store.current.volume == 2);
    assert(!store.current.endpoint[0] && !desktop_preferences_store_save(&store));
    assert(desktop_preferences_set_endpoint(&store.current, "https://new.invalid"));
    assert(desktop_preferences_store_save(&store) && desktop_preferences_store_load(&store));
    assert(store.current.mic_muted && !strcmp(store.current.endpoint, "https://new.invalid"));

    static const char corrupt[] = "version=1\nvolume=99\nmic_sensitivity=4\n";
    assert(SDL_SaveFile(store.path, corrupt, sizeof(corrupt) - 1));
    assert(!desktop_preferences_store_load(&store));
    assert(store.current.volume == 7 && store.current.mic_sensitivity == 4);
    SDL_RemovePath(store.path);
    desktop_preferences_store_close(&store);
    return 0;
}
