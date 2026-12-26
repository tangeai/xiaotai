// SPDX-License-Identifier: MIT
#include "live_choices.h"
#include "xiaotai/identity.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai/preferences.h"
#include "xiaotai/port/sys.h"

#define VALUE(id, lo, hi)                                                                                           \
    {.setting = id,                                                                                                 \
     .space = "terminal",                                                                                           \
     .key = id,                                                                                                     \
     .storage = XIAOTAI_PREFERENCE_INT,                                                                             \
     .int_type = XIAOTAI_KV_I32,                                                                                    \
     .raw_min = lo,                                                                                                 \
     .raw_max = hi}
static const xiaotai_preference_binding_t bindings[] = {
    VALUE("volume", 0, 100),
    VALUE("brightness", 5, 100),
    VALUE("variant", 0, 1),
    VALUE("muted", 0, 1),
    VALUE("sensitivity", 1, 100),
    VALUE("monitor", 0, 1),
    VALUE("speech", 0, 1),
    VALUE("cooldown", 30, 120),
    VALUE("wake", 0, 3),
    {.setting = "consent", .space = "terminal", .key = "consent", .storage = XIAOTAI_PREFERENCE_STRING},
    {.setting = "expression", .space = "terminal", .key = "expression", .storage = XIAOTAI_PREFERENCE_STRING}};
#undef VALUE
static int number(const char *key, int fallback)
{
    int32_t value = fallback;
    return xiaotai_preferences_load_int(key, fallback, &value) ? fallback : (int)value;
}
/* A restored preferences file can belong to another binding, even on the
 * same device. Bind the exact opt-ins to the existing identity. Never store
 * a second copy of an id or key. A partial write fails closed on restart. */
static int consent_tag(bool monitor, bool speech, unsigned wake, char out[XIAOTAI_PREFERENCE_TEXT_MAX])
{
    _Static_assert(XIAOTAI_PREFERENCE_TEXT_MAX > 2 * XIAOTAI_SHA256_BYTES, "consent tag size");
    out[0] = 0;
    if (!monitor && !speech && !wake) return 0;
    if (!monitor && !speech && xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT) {
        /* Offline setup may retain the slider. No listener is allowed until
         * online, and a first binding always clears this unbound selection. */
        strcpy(out, "local");
        return 0;
    }
    xiaotai_identity_t owner = {0};
    uint8_t tag[XIAOTAI_SHA256_BYTES] = {0};
    char data[XIAOTAI_IDENTITY_DEVICE_ID_MAX + 40];
    int rc = xiaotai_identity_get(&owner);
    if (!rc) {
        int n =
            snprintf(data, sizeof(data), "terminal-consent-v1|%d|%d|%u|%s", monitor, speech, wake, owner.device_id);
        rc = n < 0 || (size_t)n >= sizeof(data)
                 ? -EINVAL
                 : xiaotai_hmac_sha256(owner.device_key, strlen(owner.device_key), data, (size_t)n, tag);
    }
    xiaotai_identity_wipe(&owner, sizeof(owner));
    xiaotai_identity_wipe(data, sizeof(data));
    if (!rc) {
        static const char hex[] = "0123456789abcdef";
        for (unsigned i = 0; i < sizeof(tag); ++i) {
            out[2 * i] = hex[tag[i] >> 4];
            out[2 * i + 1] = hex[tag[i] & 15];
        }
        out[2 * sizeof(tag)] = 0;
    }
    xiaotai_identity_wipe(tag, sizeof(tag));
    return rc;
}

xiaotai_err_t live_choices_configure(void)
{
    const xiaotai_preferences_config_t cfg = {
        .bindings = bindings, .binding_count = sizeof(bindings) / sizeof(bindings[0]), .write_delay_ms = -1};
    return xiaotai_preferences_configure(&cfg);
}

void live_choices_read(live_choices_t *out)
{
    int cooldown = number("cooldown", 60);
    *out = (live_choices_t){.volume = number("volume", 65),
                            .brightness = number("brightness", 80),
                            .sensitivity = number("sensitivity", 50),
                            .muted = number("muted", 0) == 1,
                            .cooldown = cooldown == 30 || cooldown == 120 ? cooldown : 60};
    unsigned wake = (unsigned)number("wake", 0);
    const bool monitor = number("monitor", 0) == 1, speech = number("speech", 0) == 1;
    if ((!monitor && !speech && !wake) || wake > 3) return;
    char saved[XIAOTAI_PREFERENCE_TEXT_MAX] = {0}, actual[XIAOTAI_PREFERENCE_TEXT_MAX] = {0};
    if (!xiaotai_preferences_load_text("consent", saved, sizeof(saved)) &&
        !consent_tag(monitor, speech, wake, actual) && !strcmp(actual, saved)) {
        out->monitor = monitor;
        out->speech = speech;
        out->level = wake;
        /* Deployed builds stored only the three-position switch. */
        if (wake) out->sensitivity = number("sensitivity", wake == 1 ? 100 : wake == 2 ? 50 : 1);
    }
    xiaotai_identity_wipe(saved, sizeof(saved));
    xiaotai_identity_wipe(actual, sizeof(actual));
}

xiaotai_err_t live_choices_write(const live_choices_t *p, uint32_t generation)
{
    if (generation != xiaotai_identity_generation()) return XIAOTAI_ERR_INVALID_STATE;
    char tag[XIAOTAI_PREFERENCE_TEXT_MAX] = {0};
    xiaotai_err_t rc = consent_tag(p->monitor, p->speech, p->level, tag) ? XIAOTAI_FAIL : XIAOTAI_OK;
    if (generation != xiaotai_identity_generation()) rc = XIAOTAI_ERR_INVALID_STATE;
    if (!rc) rc = xiaotai_preferences_store_int("monitor", p->monitor);
    if (!rc) rc = xiaotai_preferences_store_int("speech", p->speech);
    if (!rc) rc = xiaotai_preferences_store_int("wake", p->level);
    if (!rc) rc = xiaotai_preferences_store_text("consent", tag);
    xiaotai_identity_wipe(tag, sizeof(tag));
    if (!rc) rc = xiaotai_preferences_store_int("cooldown", p->cooldown);
    if (!rc) rc = xiaotai_preferences_store_int("sensitivity", p->sensitivity);
    if (!rc) rc = xiaotai_preferences_store_int("volume", p->volume);
    if (!rc) rc = xiaotai_preferences_store_int("muted", p->muted);
    if (!rc) rc = xiaotai_preferences_store_int("brightness", p->brightness);
    return rc;
}
