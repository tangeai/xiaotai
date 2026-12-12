#include "desktop_preferences.h"
#include "../../common/include/xiaotai_ntp_config.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DESKTOP_PREFS_VERSION 1U

void desktop_preferences_defaults(desktop_preferences_t *prefs)
{
    if (!prefs) return;
    memset(prefs, 0, sizeof(*prefs));
    prefs->volume = DESKTOP_VOLUME_DEFAULT;
    prefs->mic_sensitivity = DESKTOP_MIC_SENS_DEFAULT;
    prefs->speaker_muted = false;
    prefs->mic_muted = false;
    prefs->auto_sleep_index = DESKTOP_SLEEP_DEFAULT;
    prefs->response_tone = false; /* false=女声, true=男声 (matches starter_product.c acknowledgement_male) */
    prefs->emoji_index = DESKTOP_EMOJI_DEFAULT;
    SDL_strlcpy(prefs->endpoint, DESKTOP_DEFAULT_ENDPOINT, sizeof(prefs->endpoint));
}

bool desktop_preferences_endpoint_valid(const char *endpoint)
{
    if (!endpoint || strncmp(endpoint, "https://", 8) != 0 || !endpoint[8] || endpoint[8]=='/' || strpbrk(endpoint, "@?#")) return false;
    const size_t len = strlen(endpoint);
    if (len >= DESKTOP_ENDPOINT_MAX) return false;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = (unsigned char)endpoint[i];
        if (c <= 0x20U || c >= 0x7fU || c == '"' || c == '\\') return false;
    }
    return true;
}

bool desktop_preferences_valid(const desktop_preferences_t *prefs)
{
    if (!prefs) return false;
    return (!prefs->ntp[0] || xiaotai_ntp_server_valid(prefs->ntp)) &&
           prefs->volume <= DESKTOP_VOLUME_MAX &&
           prefs->mic_sensitivity >= DESKTOP_MIC_SENS_MIN &&
           prefs->mic_sensitivity <= DESKTOP_MIC_SENS_MAX &&
           prefs->auto_sleep_index < DESKTOP_SLEEP_COUNT &&
           prefs->emoji_index < DESKTOP_EMOJI_COUNT &&
           desktop_preferences_endpoint_valid(prefs->endpoint);
}

static bool parse_u8_range(const char *value, unsigned min_v, unsigned max_v, uint8_t *out)
{
    if (!value || !*value) return false;
    char *end = NULL;
    const unsigned long parsed = strtoul(value, &end, 10);
    if (end == value || *end != '\0' || parsed < min_v || parsed > max_v) return false;
    *out = (uint8_t)parsed;
    return true;
}

static bool parse_bool_01(const char *value, bool *out)
{
    if (!value) return false;
    if (strcmp(value, "0") == 0) { *out = false; return true; }
    if (strcmp(value, "1") == 0) { *out = true; return true; }
    return false;
}

static bool decode_preferences(const char *text, desktop_preferences_t *out)
{
    if (!text || !out) return false;
    desktop_preferences_t candidate;
    desktop_preferences_defaults(&candidate);
    bool migrate_endpoint = false;
    bool saw_version = false, saw_volume = false, saw_sens = false;
    bool saw_spk = false, saw_mic = false, saw_sleep = false, saw_tone = false, saw_ep = false;
    const char *cursor = text;
    while (*cursor) {
        const char *eol = strchr(cursor, '\n');
        size_t len = eol ? (size_t)(eol - cursor) : strlen(cursor);
        while (len > 0 && cursor[len - 1] == '\r') --len;
        if (len > 0) {
            if (len >= 320) return false;
            char line[320];
            memcpy(line, cursor, len);
            line[len] = '\0';
            char *eq = strchr(line, '=');
            if (!eq) return false;
            *eq = '\0';
            const char *key = line;
            const char *val = eq + 1;
            uint8_t tmp = 0;
            if (strcmp(key, "version") == 0) {
                if (!parse_u8_range(val, DESKTOP_PREFS_VERSION, DESKTOP_PREFS_VERSION, &tmp)) return false;
                saw_version = true;
            } else if (strcmp(key, "volume") == 0) {
                if (!parse_u8_range(val, DESKTOP_VOLUME_MIN, DESKTOP_VOLUME_MAX, &candidate.volume)) return false;
                saw_volume = true;
            } else if (strcmp(key, "mic_sensitivity") == 0) {
                if (!parse_u8_range(val, DESKTOP_MIC_SENS_MIN, DESKTOP_MIC_SENS_MAX, &candidate.mic_sensitivity)) return false;
                saw_sens = true;
            } else if (strcmp(key, "speaker_muted") == 0) {
                if (!parse_bool_01(val, &candidate.speaker_muted)) return false;
                saw_spk = true;
            } else if (strcmp(key, "mic_muted") == 0) {
                if (!parse_bool_01(val, &candidate.mic_muted)) return false;
                saw_mic = true;
            } else if (strcmp(key, "auto_sleep_index") == 0) {
                if (!parse_u8_range(val, 0, DESKTOP_SLEEP_COUNT - 1, &candidate.auto_sleep_index)) return false;
                saw_sleep = true;
            } else if (strcmp(key, "response_tone") == 0) {
                if (!parse_bool_01(val, &candidate.response_tone)) return false;
                saw_tone = true;
            } else if (strcmp(key, "emoji_index") == 0) {
                if (!parse_u8_range(val, 0, DESKTOP_EMOJI_COUNT - 1, &candidate.emoji_index)) return false;
            } else if (strcmp(key, "ntp") == 0) {
                if (*val && !xiaotai_ntp_server_valid(val)) return false;
                SDL_strlcpy(candidate.ntp, val, sizeof(candidate.ntp));
            } else if (strcmp(key, "endpoint") == 0) {
                // An old URL may contain sensitive query parameters. Keep audio
                // preferences but do not connect to it or a different default.
                if (!desktop_preferences_endpoint_valid(val)) migrate_endpoint = true;
                else SDL_strlcpy(candidate.endpoint, val, sizeof(candidate.endpoint));
                saw_ep = true;
            } else {
                return false;
            }
        }
        if (!eol) break;
        cursor = eol + 1;
    }
    if (!saw_version || !saw_volume || !saw_sens || !saw_spk || !saw_mic ||
        !saw_sleep || !saw_tone || !saw_ep || !desktop_preferences_valid(&candidate)) {
        return false;
    }
    if (migrate_endpoint) candidate.endpoint[0] = 0;
    *out = candidate;
    return true;
}

void desktop_preferences_store_open(desktop_preferences_store_t *store,
                                    const char *profile_dir)
{
    if (!store) return;
    memset(store, 0, sizeof(*store));
    desktop_preferences_defaults(&store->current);
    char *directory = profile_dir && *profile_dir ?
        SDL_strdup(profile_dir) : SDL_GetPrefPath("Tange", "XiaoTai Desktop");
    if (directory && *directory) {
        const char last = directory[SDL_strlen(directory) - 1];
        SDL_asprintf(&store->path, "%s%spreferences.cfg", directory,
                     (last == '/' || last == '\\') ? "" : "/");
    }
    SDL_free(directory);
    (void)desktop_preferences_store_load(store);
}

void desktop_preferences_store_close(desktop_preferences_store_t *store)
{
    if (!store) return;
    SDL_free(store->path);
    store->path = NULL;
}

bool desktop_preferences_store_load(desktop_preferences_store_t *store)
{
    if (!store) return false;
    desktop_preferences_defaults(&store->current);
    if (!store->path) return false;
    SDL_PathInfo info;
    if (!SDL_GetPathInfo(store->path, &info) || info.type != SDL_PATHTYPE_FILE ||
        info.size <= 0 || info.size > 2048) {
        return false;
    }
    size_t size = 0;
    char *data = SDL_LoadFile(store->path, &size);
    if (!data) return false;
    desktop_preferences_t loaded;
    const bool ok = decode_preferences(data, &loaded);
    SDL_free(data);
    if (ok) store->current = loaded;
    return ok;
}

bool desktop_preferences_store_save(desktop_preferences_store_t *store)
{
    if (!store) return false;
    if (store->reset_in_progress || !store->path ||
        !desktop_preferences_valid(&store->current)) {
        store->save_status = DESKTOP_PREF_SAVE_FAILED;
        return false;
    }
    char buffer[1024];
    const int n = SDL_snprintf(
        buffer, sizeof(buffer),
        "version=%u\nvolume=%u\nmic_sensitivity=%u\nspeaker_muted=%u\n"
        "mic_muted=%u\nauto_sleep_index=%u\nresponse_tone=%u\nemoji_index=%u\nendpoint=%s\nntp=%s\n",
        DESKTOP_PREFS_VERSION,
        (unsigned)store->current.volume,
        (unsigned)store->current.mic_sensitivity,
        store->current.speaker_muted ? 1U : 0U,
        store->current.mic_muted ? 1U : 0U,
        (unsigned)store->current.auto_sleep_index,
        store->current.response_tone ? 1U : 0U,
        (unsigned)store->current.emoji_index,
        store->current.endpoint, store->current.ntp);
    if (n <= 0 || (size_t)n >= sizeof(buffer)) {
        store->save_status = DESKTOP_PREF_SAVE_FAILED;
        return false;
    }
    char *tmp = NULL;
    if (SDL_asprintf(&tmp, "%s.%08x.tmp", store->path, SDL_rand_bits()) < 0) {
        store->save_status = DESKTOP_PREF_SAVE_FAILED;
        return false;
    }
    const bool ok = SDL_SaveFile(tmp, buffer, (size_t)n) &&
                    SDL_RenamePath(tmp, store->path);
    if (!ok) {
        SDL_RemovePath(tmp);
        store->save_status = DESKTOP_PREF_SAVE_FAILED;
    } else {
        store->save_status = DESKTOP_PREF_SAVE_SAVED;
    }
    SDL_free(tmp);
    return ok;
}

bool desktop_preferences_store_begin_reset(desktop_preferences_store_t *store)
{
    if (!store || store->reset_in_progress) return false;
    store->reset_in_progress = true;
    return true;
}

bool desktop_preferences_store_clear(desktop_preferences_store_t *store)
{
    if (!store || !store->reset_in_progress) return false;
    if (store->path) {
        SDL_PathInfo info;
        if (SDL_GetPathInfo(store->path, &info)) {
            if (!SDL_RemovePath(store->path)) {
                store->save_status = DESKTOP_PREF_SAVE_FAILED;
                return false;
            }
        }
    }
    desktop_preferences_defaults(&store->current);
    store->save_status = DESKTOP_PREF_SAVE_IDLE;
    return true;
}

void desktop_preferences_store_end_reset(desktop_preferences_store_t *store)
{
    if (!store) return;
    store->reset_in_progress = false;
}

bool desktop_preferences_step_volume(desktop_preferences_t *prefs, int delta)
{
    if (!prefs || delta == 0) return false;
    const int next = (int)prefs->volume + delta;
    const uint8_t clamped = next < DESKTOP_VOLUME_MIN ? DESKTOP_VOLUME_MIN :
                            next > DESKTOP_VOLUME_MAX ? DESKTOP_VOLUME_MAX : (uint8_t)next;
    if (clamped == prefs->volume) return false;
    prefs->volume = clamped;
    return true;
}

bool desktop_preferences_step_mic_sensitivity(desktop_preferences_t *prefs, int delta)
{
    if (!prefs || delta == 0) return false;
    const int next = (int)prefs->mic_sensitivity + delta;
    const uint8_t clamped = next < DESKTOP_MIC_SENS_MIN ? DESKTOP_MIC_SENS_MIN :
                            next > DESKTOP_MIC_SENS_MAX ? DESKTOP_MIC_SENS_MAX : (uint8_t)next;
    if (clamped == prefs->mic_sensitivity) return false;
    prefs->mic_sensitivity = clamped;
    return true;
}

bool desktop_preferences_set_endpoint(desktop_preferences_t *prefs, const char *endpoint)
{
    if (!prefs || !desktop_preferences_endpoint_valid(endpoint)) return false;
    SDL_strlcpy(prefs->endpoint, endpoint, sizeof(prefs->endpoint));
    return true;
}

const char *desktop_preferences_sleep_label(uint8_t index)
{
    static const char *const labels[DESKTOP_SLEEP_COUNT] = {
        "1 分钟", "5 分钟", "10 分钟", "30 分钟", "永不",
    };
    return index < DESKTOP_SLEEP_COUNT ? labels[index] : labels[DESKTOP_SLEEP_DEFAULT];
}

const char *desktop_preferences_mic_sens_label(uint8_t level)
{
    static const char *const labels[5] = {
        "1 档 (柔和)", "2 档 (较低)", "3 档 (标准)", "4 档 (增强)", "5 档 (最高)",
    };
    return (level >= 1 && level <= 5) ? labels[level - 1] : labels[3];
}
