// SPDX-License-Identifier: MIT
/* Real embedded WAV, prompt loader, resampler and worker. Only the endpoint is synthetic. */
#undef NDEBUG
#include <assert.h>

static atomic_uint guide_opens, guide_closes, guide_pcm, guide_samples, guide_loads, guide_erases;
static atomic_int guide_error;
static atomic_bool inject_busy, snapshot_blocked, hold_retirement;
static bool reject_retire, lose_timer, next_snapshot;
static atomic_uint missed_posts, held_timer;

xiaotai_media_status_t __real_xiaotai_media_get_output(unsigned *, bool *);
xiaotai_media_status_t __wrap_xiaotai_media_get_output(unsigned *volume, bool *muted)
{
    if (xiaotai_on_owner() && atomic_exchange(&inject_busy, false)) next_snapshot = true;
    return __real_xiaotai_media_get_output(volume, muted);
}

xiaotai_err_t __real_xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *);
xiaotai_err_t __wrap_xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    if (xiaotai_on_owner() && next_snapshot) {
        next_snapshot = false;
        snapshot_blocked = true;
        return XIAOTAI_ERR_BUSY;
    }
    return __real_xiaotai_ui_snapshot(out);
}

/* Leave the first cleanup timer pending, as if the framework stopped
 * before dispatch. Retain the actual timer ID so cancellation still works. */
xiaotai_err_t __real_xiaotai_timer_start(uint32_t, xiaotai_timer_fn_t, void *, uint32_t *);
xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t delay, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    if (xiaotai_on_owner() && lose_timer && delay == 100) {
        lose_timer = false;
        xiaotai_err_t rc = __real_xiaotai_timer_start(60000, fn, ctx, id);
        if (!rc) held_timer = *id;
        return rc;
    }
    return __real_xiaotai_timer_start(delay, fn, ctx, id);
}
static const uint8_t *guide_asset;
static xiaotai_live_system_hooks_t guide_hooks;
static xiaotai_live_media_ops_t guide_media;
static xiaotai_live_binding_env_t guide_env;

void __real_xiaotai_live_set_system_hooks(const xiaotai_live_system_hooks_t *);
void __wrap_xiaotai_live_set_system_hooks(const xiaotai_live_system_hooks_t *hooks)
{
    if (hooks) guide_hooks = *hooks;
    __real_xiaotai_live_set_system_hooks(hooks);
}

xiaotai_err_t __real_xiaotai_live_binding_configure(const xiaotai_live_binding_env_t *);
xiaotai_err_t __wrap_xiaotai_live_binding_configure(const xiaotai_live_binding_env_t *env)
{
    if (env) guide_env = *env;
    return __real_xiaotai_live_binding_configure(env);
}

static xiaotai_err_t speaker_open(void *ctx)
{
    (void)ctx;
    ++guide_opens;
    return XIAOTAI_OK;
}

static xiaotai_err_t speaker_close(void *ctx)
{
    (void)ctx;
    ++guide_closes;
    return XIAOTAI_OK;
}

static xiaotai_err_t speaker_level(void *ctx, uint8_t volume)
{
    (void)ctx;
    (void)volume;
    return XIAOTAI_OK;
}

static xiaotai_err_t speaker_enable(void *ctx, bool enable)
{
    (void)ctx;
    (void)enable;
    return XIAOTAI_OK;
}

static xiaotai_err_t speaker_pcm(void *ctx, void *block, size_t bytes)
{
    (void)ctx;
    assert(bytes && bytes <= 640 && !(bytes % 2));
    int16_t *samples = block;
    for (size_t i = 0; i < bytes / 2; ++i) {
        if (samples[i]) {
            ++guide_pcm;
            break;
        }
    }
    guide_samples += bytes / 2;
    return XIAOTAI_OK;
}

static const xiaotai_audio_output_t *guide_speaker(void *ctx, size_t index)
{
    (void)ctx;
    static const xiaotai_audio_output_t speaker = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 320}, .open = speaker_open, .close = speaker_close,
        .set_enabled = speaker_enable, .set_volume = speaker_level, .write = speaker_pcm,
    };
    return index ? NULL : &speaker;
}

xiaotai_media_status_t __real_xiaotai_media_load_prompt(uint32_t, const uint8_t *, size_t);
xiaotai_media_status_t __real_xiaotai_media_prompt_start(uint64_t, uint32_t, const xiaotai_media_prompt_options_t *);
xiaotai_media_status_t __real_xiaotai_media_prompt_cancel(uint64_t);
