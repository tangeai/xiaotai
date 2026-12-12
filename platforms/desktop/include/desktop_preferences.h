#ifndef XIAOTAI_DESKTOP_PREFERENCES_H
#define XIAOTAI_DESKTOP_PREFERENCES_H

#include <stdbool.h>
#include <stdint.h>

#define DESKTOP_DEFAULT_ENDPOINT "https://ep-open.tangeopen.com"

enum {
    DESKTOP_VOLUME_MIN = 0,
    DESKTOP_VOLUME_MAX = 10,
    DESKTOP_VOLUME_DEFAULT = 7,
    DESKTOP_MIC_SENS_MIN = 1,
    DESKTOP_MIC_SENS_MAX = 5,
    DESKTOP_MIC_SENS_DEFAULT = 4,
    DESKTOP_SLEEP_COUNT = 5,
    DESKTOP_SLEEP_DEFAULT = 1,
    DESKTOP_EMOJI_COUNT = 21,
    DESKTOP_EMOJI_DEFAULT = 0,
    DESKTOP_ENDPOINT_MAX = 256,
};

typedef enum {
    DESKTOP_PREF_SAVE_IDLE = 0,
    DESKTOP_PREF_SAVE_SAVED,
    DESKTOP_PREF_SAVE_FAILED,
} desktop_pref_save_status_t;

typedef struct {
    uint8_t volume;
    uint8_t mic_sensitivity;
    bool speaker_muted;
    bool mic_muted;
    uint8_t auto_sleep_index;
    bool response_tone;
    uint8_t emoji_index;
    char ntp[254];
    char endpoint[DESKTOP_ENDPOINT_MAX];
} desktop_preferences_t;

typedef struct {
    desktop_preferences_t current;
    desktop_pref_save_status_t save_status;
    bool reset_in_progress;
    char *path;
} desktop_preferences_store_t;

void desktop_preferences_defaults(desktop_preferences_t *prefs);
bool desktop_preferences_valid(const desktop_preferences_t *prefs);
bool desktop_preferences_endpoint_valid(const char *endpoint);

void desktop_preferences_store_open(desktop_preferences_store_t *store,
                                    const char *profile_dir);
void desktop_preferences_store_close(desktop_preferences_store_t *store);
bool desktop_preferences_store_load(desktop_preferences_store_t *store);
bool desktop_preferences_store_save(desktop_preferences_store_t *store);
bool desktop_preferences_store_begin_reset(desktop_preferences_store_t *store);
bool desktop_preferences_store_clear(desktop_preferences_store_t *store);
void desktop_preferences_store_end_reset(desktop_preferences_store_t *store);

/* Clamped mutations without wraparound per PRODUCT_INTERACTION_PROFILES §6.2.2. */
bool desktop_preferences_step_volume(desktop_preferences_t *prefs, int delta);
bool desktop_preferences_step_mic_sensitivity(desktop_preferences_t *prefs, int delta);
bool desktop_preferences_set_endpoint(desktop_preferences_t *prefs, const char *endpoint);
const char *desktop_preferences_sleep_label(uint8_t index);
const char *desktop_preferences_mic_sens_label(uint8_t level);

#endif
