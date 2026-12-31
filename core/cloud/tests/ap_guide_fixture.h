// SPDX-License-Identifier: MIT
/* Exercise the real idle player, replacing only the speaker and injected errors. */
#pragma once
#define AP_CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

static bool ap_test;
static atomic_uint ap_loads, ap_slot, ap_audible, ap_gain;
static enum { FINISH, LOAD_FAIL, START_FAIL, BIND, RING, CALL, RESET } ap_action;
static xiaotai_live_media_ops_t ap_ops;
static bool (*ap_binding_load)(const uint8_t *, size_t);

static xiaotai_live_system_hooks_t ap_hooks;

void __real_xiaotai_live_set_system_hooks(const xiaotai_live_system_hooks_t *);
void __wrap_xiaotai_live_set_system_hooks(const xiaotai_live_system_hooks_t *hooks)
{
    if (ap_test && hooks) ap_hooks = *hooks;
    __real_xiaotai_live_set_system_hooks(hooks);
}

xiaotai_err_t __real_xiaotai_live_binding_configure(const xiaotai_live_binding_env_t *);
xiaotai_err_t __wrap_xiaotai_live_binding_configure(const xiaotai_live_binding_env_t *env)
{
    if (ap_test && env) ap_binding_load = env->voice_load;
    return __real_xiaotai_live_binding_configure(env);
}

static xiaotai_err_t ap_device(void *ctx)
{
    (void)ctx;
    return XIAOTAI_OK;
}

static xiaotai_err_t ap_volume(void *ctx, uint8_t gain)
{
    (void)ctx;
    ap_gain = gain;
    return XIAOTAI_OK;
}

static xiaotai_err_t ap_write(void *ctx, void *data, size_t bytes)
{
    (void)ctx;
    for (size_t i = 0; i < bytes; ++i)
        if (((uint8_t *)data)[i]) { ++ap_audible; break; }
    return XIAOTAI_OK;
}

static const xiaotai_audio_output_t *ap_output(void *ctx, size_t index)
{
    (void)ctx;
    static const xiaotai_audio_output_t speaker = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 320}, .open = ap_device, .close = ap_device,
        .set_volume = ap_volume, .write = ap_write};
    return ap_test && !index ? &speaker : NULL;
}

xiaotai_media_status_t __real_xiaotai_media_load_prompt(uint32_t, const uint8_t *, size_t);
xiaotai_media_status_t __real_xiaotai_media_prompt_start(uint64_t, uint32_t, const xiaotai_media_prompt_options_t *);
xiaotai_media_status_t __real_xiaotai_media_prompt_cancel(uint64_t);

static xiaotai_media_status_t ap_load(uint32_t id, const uint8_t *wav, size_t bytes)
{
    /* After a failed start, force two erase retries before releasing 779. */
    static unsigned erase_attempt;
    static int64_t last_erase;
    if (!id && ap_slot == 779 && ap_action == START_FAIL) {
        const int64_t now = xiaotai_time_us();
        if (erase_attempt) AP_CHECK(now - last_erase >= (int64_t)erase_attempt * 90000);
        last_erase = now;
        if (++erase_attempt <= 2) return XIAOTAI_MEDIA_BUSY;
        erase_attempt = 0;
    }
    if (id) {
        AP_CHECK(xiaotai_on_owner() && !ap_slot);
        if (id == 778) return XIAOTAI_MEDIA_OK;
        AP_CHECK(id == 779 && bytes > 44 && !memcmp(wav, "RIFF", 4));
        ++ap_loads;
        if (ap_action == LOAD_FAIL) return XIAOTAI_MEDIA_NO_MEMORY;
    }
    const xiaotai_media_status_t rc = __real_xiaotai_media_load_prompt(id, wav, bytes);
    if (!rc) ap_slot = id;
    return rc;
}

static xiaotai_media_status_t ap_start(uint64_t gen, uint32_t id, const xiaotai_media_prompt_options_t *opts)
{
    if (id == XIAOTAI_MEDIA_PROMPT_RINGTONE) {
        AP_CHECK(!ap_slot);
        return XIAOTAI_MEDIA_OK;
    }
    AP_CHECK(gen && id == 779 && ap_slot == id && opts && opts->repeat_count == 1);
    if (ap_action == START_FAIL) return XIAOTAI_MEDIA_IO;
    return __real_xiaotai_media_prompt_start(gen, id, opts);
}

static void ap_takeover(void *ctx)
{
    (void)ctx;
    AP_CHECK(ap_slot == 779);
    AP_CHECK(ap_hooks.on_local_guide &&
             ap_hooks.on_local_guide(XIAOTAI_LIVE_GUIDE_WECHAT_AUTHORIZATION, live_next_prompt_generation(),
                                     ap_hooks.ctx) == XIAOTAI_ERR_NOT_SUPPORTED);
    if (ap_action == BIND) {
        AP_CHECK(ap_binding_load && ap_binding_load((const uint8_t[]){1}, 1));
    } else if (ap_action == RING) {
        AP_CHECK(!ap_ops.prompt_start(live_next_prompt_generation(), XIAOTAI_MEDIA_PROMPT_RINGTONE, NULL));
    } else {
        /* The player must be retired even if the new media config is invalid. */
        AP_CHECK(ap_ops.prepare_profile(1, NULL, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_LIVE));
    }
    AP_CHECK(!ap_slot);
}

static void ap_wait(atomic_uint *value, unsigned target)
{
    const int64_t end = xiaotai_time_us() + 2000000;
    while (*value < target && xiaotai_time_us() < end) xiaotai_delay_ms(5);
    AP_CHECK(*value >= target);
}

static void ap_settings(unsigned pct, bool muted)
{
    unsigned level;
    bool mute;
    AP_CHECK(!xiaotai_media_get_output(&level, &mute) && level == pct && mute == muted);
}
