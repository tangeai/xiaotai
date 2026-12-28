// SPDX-License-Identifier: MIT
/* Real owner, detached worker and result readers, with a scripted recognition
 * service. No network, microphone, disk or access to a user account. */
#include "live_session_internal.h"

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "live_watch.h"
#include "sound_results.h"
#include "local.h"
#include "xiaotai/identity.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "view_model_fixture.h"

static live_state_t state;
live_variant_t g_live_variant;
static uint32_t epoch = 7;
static int64_t now = 1000000;
static bool locked;
static atomic_uint entered, finished;
static atomic_bool reply, canceled, defer_cancel, hold_open;
static atomic_uint opening;
static uint32_t opens, posts, cancels, closed;
static atomic_bool hold_cancel;
static xiaotai_signal_t closing, shutdown_wait, paused;

/* CMake can observe both waits directly. The standalone terminal replay
 * synchronizes at the service return and shutdown entry instead. */
#if defined(SOUND_TEST_WRAP_WAITS)
static _Thread_local bool joining, finishing, announced;

void __real_xiaotai_delay_ms(uint32_t);
void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    assert(!joining && !finishing);
    __real_xiaotai_delay_ms(ms);
}

bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *sig, uint32_t ms)
{
    if (joining && !announced) {
        announced = true;
        xiaotai_signal_give(&shutdown_wait);
    }
    if (finishing) {
        finishing = false;
        xiaotai_signal_give(&closing);
    }
    return __real_xiaotai_signal_take(sig, ms);
}
#endif

static void pause_session(void *ctx)
{
    (void)ctx;
    live_local_sound_pause();
    xiaotai_signal_give(&paused);
    xiaotai_task_exit();
}
static char fixture, request_id[65];
static xiaotai_cloud_recognition_query request;
static xiaotai_cloud_recognition_info info;
static live_watch_status_t path;
static int16_t pcm[32000];
static xiaotai_media_local_clip_t clip = {.ticket = 18, .samples = 32000, .pcm = pcm};

live_state_t *live_state_ptr(void)
{
    return &state;
}
void live_lock_acquire(void)
{
    assert(!locked);
    locked = true;
}
bool live_lock_try_acquire(void)
{
    if (locked) return false;
    live_lock_acquire();
    return true;
}
void live_lock_release(void)
{
    assert(locked);
    locked = false;
}
void live_watch_relinquish_owner(void) {}
static uint64_t revoked;
void live_report_revocation(uint64_t login)
{
    assert(!locked && !revoked);
    revoked = login;
}
uint32_t xiaotai_identity_generation(void)
{
    return epoch;
}
void xiaotai_identity_wipe(void *p, size_t n)
{
    memset(p, 0, n);
}
uint32_t xiaotai_random(void)
{
    return clip.ticket;
}
int64_t __wrap_xiaotai_time_us(void)
{
    return now;
}
void __real_xiaotai_task_exit(void) __attribute__((noreturn));
void __wrap_xiaotai_task_exit(void)
{
    atomic_fetch_add(&finished, 1);
    __real_xiaotai_task_exit();
}

/* Script domain decisions like the other recognition operations. The
 * standalone terminal replay links no cloud implementation. */
static unsigned classifications;
xiaotai_cloud_service_request_result xiaotai_cloud_recognition_classify(
    xiaotai_cloud_recognition_op op, xiaotai_err_t result, const xiaotai_cloud_recognition_info *reply_info)
{
    assert(reply_info && reply_info->op == op && reply_info->error == result);
    ++classifications;
    if (op == XIAOTAI_RECOGNITION_SUBMIT) {
        assert(result == XIAOTAI_ERR_TIMEOUT);
        return XIAOTAI_CLOUD_SERVICE_REQUEST_UNCONFIRMED;
    }
    assert(op == XIAOTAI_RECOGNITION_STATUS && result == XIAOTAI_ERR_NOT_FOUND);
    return XIAOTAI_CLOUD_SERVICE_REQUEST_NOT_FOUND;
}

xiaotai_err_t xiaotai_cloud_recognition_open(xiaotai_cloud_service_session *cs,
                                             const xiaotai_cloud_recognition_query *q,
                                             xiaotai_cloud_recognition_request **handle)
{
    /* Pause after the epoch check and before any session access. */
    if (atomic_load(&hold_open)) {
        atomic_fetch_add(&opening, 1U);
        for (unsigned i = 0; atomic_load(&hold_open); ++i) {
            assert(i < 3000);
            xiaotai_delay_ms(1);
        }
    }
    assert(cs == state.cloud_session && q->id.serial > request.id.serial && q->id.epoch == epoch);
    ++opens;
    request = *q;
    *handle = (void *)&fixture;
    atomic_store(&canceled, false);
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_cloud_recognition_execute(xiaotai_cloud_recognition_request *r, const void *data, size_t bytes,
                                                uint32_t timeout)
{
    assert((void *)r == &fixture && timeout && timeout <= 15000);
    if (request.op == XIAOTAI_RECOGNITION_SUBMIT) {
        assert(bytes == sizeof pcm && data != pcm && !memcmp(data, pcm, bytes));
        assert(request.config_revision == 9 && *request.request_id);
        if (!posts)
            memcpy(request_id, request.request_id, sizeof request_id);
        else if (posts == 1)
            assert(!strcmp(request_id, request.request_id));
        ++posts;
    } else {
        assert(!data && !bytes);
        if (request.op == XIAOTAI_RECOGNITION_STATUS) assert(!strcmp(request_id, request.request_id));
    }
    atomic_fetch_add(&entered, 1);
    for (int i = 0; !atomic_load(&reply) && !atomic_load(&canceled); i++) {
        assert(i < 3000);
        xiaotai_delay_ms(1);
    }
    /* Detach notification from transport completion. The caller must be
     * able to revoke consent without waiting for a blocked HTTP worker. */
    for (int i = 0; atomic_load(&defer_cancel); ++i) {
        assert(i < 3000);
        xiaotai_delay_ms(1);
    }
    atomic_store(&reply, false);
#if defined(SOUND_TEST_WRAP_WAITS)
    finishing = atomic_load(&hold_cancel);
#else
    if (hold_cancel) xiaotai_signal_give(&closing);
#endif
    return atomic_load(&canceled) ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_OK;
}
xiaotai_err_t xiaotai_cloud_recognition_cancel(xiaotai_cloud_recognition_request *r, xiaotai_cloud_recognition_id id)
{
    assert((void *)r == &fixture && id.epoch == request.id.epoch && id.serial == request.id.serial);
    ++cancels;
    atomic_store(&canceled, true);
    if (hold_cancel) {
        assert(xiaotai_signal_take(&shutdown_wait, 2000));
        hold_cancel = false;
    }
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_cloud_recognition_read(const xiaotai_cloud_recognition_request *r,
                                             xiaotai_cloud_recognition_info *v)
{
    assert((const void *)r == &fixture);
    assert(!hold_cancel);
    *v = info;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_cloud_recognition_result_at(const xiaotai_cloud_recognition_request *r, uint32_t i,
                                                  xiaotai_cloud_recognition_result *out)
{
    assert((const void *)r == &fixture && i < info.result_count);
    *out = (xiaotai_cloud_recognition_result){
        .has_result = true, .state = XIAOTAI_RECOGNITION_SUCCEEDED, .speech = XIAOTAI_RECOGNITION_SPEECH_READY};
    /* A later status may sort the same two results differently. */
    const bool second = info.status_revision == 12 ? i == 0 : i == 1;
    strcpy(out->item_id, second ? "second" : "first");
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_cloud_recognition_read_text(const xiaotai_cloud_recognition_request *r,
                                                  xiaotai_cloud_recognition_text f, uint32_t i, uint32_t label,
                                                  char *dst, size_t cap, size_t *needed)
{
    assert((const void *)r == &fixture && i < info.result_count && !label);
    const char *s = f == XIAOTAI_RECOGNITION_SUMMARY ? "wind" : "";
    *needed = strlen(s) + 1;
    if (!dst || cap < *needed) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(dst, s, *needed);
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_cloud_recognition_take_audio(xiaotai_cloud_recognition_request *r, uint8_t **wav,
                                                   size_t *bytes)
{
    assert((void *)r == &fixture);
    *wav = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, 42);
    *bytes = 42;
    return *wav ? XIAOTAI_OK : XIAOTAI_ERR_NO_MEM;
}
xiaotai_err_t xiaotai_cloud_recognition_close(xiaotai_cloud_recognition_request **r)
{
    assert((void *)*r == &fixture);
    assert(!hold_cancel);
    ++closed;
    *r = NULL;
    return XIAOTAI_OK;
}

static void await_count(atomic_uint *p, unsigned n)
{
    for (unsigned i = 0; atomic_load(p) < n; ++i) {
        assert(i < 3000);
        xiaotai_delay_ms(1);
    }
    assert(atomic_load(p) == n);
}
static void tick(bool admitted)
{
    path.config = (live_watch_config_t){0};
    live_sound_tick_owner(admitted, &path.config);
    live_sound_publish_owner(&path, admitted);
}
static unsigned step;
static void expect(xiaotai_cloud_recognition_op op)
{
    await_count(&entered, ++step);
    assert(request.op == op);
}
static void answer(xiaotai_cloud_recognition_info result)
{
    info = result;
    info.op = request.op;
    atomic_store(&reply, true);
    await_count(&finished, step);
    tick(true);
}
static void policy(void)
{
    expect(XIAOTAI_RECOGNITION_CONFIG);
    answer((xiaotai_cloud_recognition_info){
        .config_revision = 9, .cap_samples = 64000, .effective_enabled = true, .monthly_limit = 6, .used = 2});
    assert(s_view.sound.remaining == 4 && s_view.sound.enabled && path.config.samples == 64000);
}

int main(void)
{
    state.registered = true;
    s_view.snap.binding.state = XIAOTAI_UI_BOUND;
    s_view.snap.online = true;
    state.cloud_session = (void *)&fixture;
    live_local_sound_resume();
    live_sound_init_owner(false, false, 30);
    tick(true);
    assert(!path.config.samples && !s_view.sound.enabled && !s_view.sound.requested);
    xiaotai_ui_request_t control = {
        .action = XIAOTAI_UI_SOUND_CONTROL, .muted = XIAOTAI_UI_SOUND_ENABLE, .value = 1};
    live_sound_control_owner(&control);
    tick(true);
    policy();
    pcm[10] = -12;
    live_sound_submit_owner(&clip);
    tick(true);
    expect(XIAOTAI_RECOGNITION_SUBMIT);
    answer((xiaotai_cloud_recognition_info){.started = true, .error = XIAOTAI_ERR_TIMEOUT});
    assert(posts == 1 && s_view.sound.pending == 1);
    for (unsigned i = 0; i < 2; i++) {
        now += 3100000;
        tick(true);
        expect(XIAOTAI_RECOGNITION_STATUS);
        answer(
            (xiaotai_cloud_recognition_info){.started = true, .error = XIAOTAI_ERR_NOT_FOUND});
        assert(posts == 1);
    }
    now += 3100000;
    tick(true);
    expect(XIAOTAI_RECOGNITION_SUBMIT);
    assert(posts == 2 && classifications == 3);
    answer((xiaotai_cloud_recognition_info){.started = true, .status_revision = 11, .result_count = 2});
    uint64_t revision = s_view.sound.results_revision;
    assert(revision && s_view.sound.count == 2 && s_view.sound.pending == 0);
    xiaotai_ui_sound_text_t text;
    assert(!xiaotai_ui_sound_text(revision, 1, XIAOTAI_UI_SOUND_SUMMARY, 0, 0, &text) && !strcmp(text.text, "wind"));
    control.muted = XIAOTAI_UI_SOUND_REPLAY;
    control.generation = revision;
    assert(live_sound_check_locked(&control) == XIAOTAI_ERR_NOT_ALLOWED);
    control.muted = XIAOTAI_UI_SOUND_SPEECH;
    live_sound_control_owner(&control);
    tick(true);
    control.muted = XIAOTAI_UI_SOUND_REPLAY;
    assert(!live_sound_check_locked(&control));
    live_sound_control_owner(&control);
    tick(true);
    expect(XIAOTAI_RECOGNITION_SPEECH);
    assert(!strcmp(request.item_id, "second"));
    answer((xiaotai_cloud_recognition_info){.started = true});
    assert(live_sound_playback_owner());
    tick(false);
    assert(!live_sound_playback_owner() && !path.config.samples);
    now += 2100000;
    tick(true);
    expect(XIAOTAI_RECOGNITION_STATUS);
    answer((xiaotai_cloud_recognition_info){.started = true, .status_revision = 12, .result_count = 2});
    assert(s_view.sound.results_revision != revision &&
           live_sound_check_locked(&control) == XIAOTAI_ERR_INVALID_STATE);
    expect(XIAOTAI_RECOGNITION_SPEECH);
    assert(!strcmp(request.item_id, "first"));
    control.muted = XIAOTAI_UI_SOUND_ENABLE;
    control.value = 0;
    live_sound_control_owner(&control);
    await_count(&finished, step);
    tick(true);
    assert(!s_view.sound.enabled && !s_view.sound.count && !s_view.sound.active && !s_view.sound.pending);
    assert(!live_sound_playback_owner() && cancels == 1);

    control.value = 1;
    live_sound_control_owner(&control);
    tick(true);
    policy();
    clip.ticket++;
    live_sound_submit_owner(&clip);
    tick(true);
    expect(XIAOTAI_RECOGNITION_SUBMIT);
    s_view.snap.online = false;
    tick(true);
    await_count(&finished, step);
    tick(true);
    assert(!s_view.sound.active && !s_view.sound.pending && !s_view.sound.results_revision && cancels == 2);
    s_view.snap.online = true;
    tick(true);
    policy();
    ++clip.ticket;
    live_sound_submit_owner(&clip);
    tick(true);
    expect(XIAOTAI_RECOGNITION_SUBMIT);
    ++epoch;
    atomic_store(&defer_cancel, true);
    live_sound_revoke_owner();
    tick(true);
    assert(!s_view.sound.count && !s_view.sound.requested && !s_view.sound.pending);
    assert(atomic_load(&finished) == step - 1 && !path.config.samples);
    atomic_store(&defer_cancel, false);
    await_count(&finished, step);
    tick(true);
    assert(cancels == 3 && !s_view.sound.enabled && !s_view.sound.count && !s_view.sound.pending);
    assert(!path.config.samples && !s_view.sound.requested && !s_view.sound.results_revision);
    g_live_variant.login = 123;
    live_sound_control_owner(&control);
    tick(true);
    expect(XIAOTAI_RECOGNITION_CONFIG);
    answer((xiaotai_cloud_recognition_info){.error = XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND});
    assert(revoked == 123);
    live_sound_reset_owner();
    assert(!locked && opens == closed && opens == step);
    /* Failed listener, logout and restart share the same session barrier.
     * The owner must return while open is paused and no subsequent borrower
     * may overtake close, even if login races with cancellation. */
    for (unsigned phase = 0; phase < 3; ++phase) {
        xiaotai_cloud_recognition_query q = {
            .op = XIAOTAI_RECOGNITION_CONFIG, .id = {epoch, request.id.serial + 1U}};
        assert(sound_worker_start(state.cloud_session, &q, 0, NULL) == XIAOTAI_ERR_INVALID_STATE);
        live_local_sound_resume();
        atomic_store(&hold_open, true);
        assert(!sound_worker_start(state.cloud_session, &q, 0, NULL));
        await_count(&opening, phase + 1U);
        if (phase == 1U)
            live_local_sound_pause();
        else
            live_sound_reset_owner();
        live_local_sound_resume();
        assert(!live_local_sound_idle());
        assert(sound_worker_start(state.cloud_session, &q, 0, NULL) == XIAOTAI_ERR_BUSY);
        atomic_store(&hold_open, false);
        await_count(&finished, ++step);
        assert(live_local_sound_idle() && closed == step && opens == closed);
        sound_reply_t old;
        assert(sound_worker_take(&old) && old.canceled && old.rc == XIAOTAI_ERR_INVALID_STATE);
        sound_reply_dispose(&old);
        ++epoch;
    }
    sound_worker_shutdown();
    assert(cancels == 6);
    assert(!xiaotai_signal_init(&closing) && !xiaotai_signal_init(&shutdown_wait));
    assert(!xiaotai_signal_init(&paused));
    for (unsigned i = 0; i < 32; ++i) {
        live_local_sound_resume();
        xiaotai_cloud_recognition_query q = {
            .op = XIAOTAI_RECOGNITION_CONFIG, .id = {epoch, request.id.serial + 1U}};
        hold_cancel = true;
        assert(!sound_worker_start(state.cloud_session, &q, 0, NULL));
        await_count(&entered, ++step);
        xiaotai_task_t task;
        assert(!xiaotai_task_create(&(xiaotai_task_config_t){
            .name = "pause", .entry = pause_session, .stack_bytes = 65536,
            .stack = XIAOTAI_MEM_INTERNAL, .priority = 3, .core = XIAOTAI_CORE_ANY}, &task));
        assert(xiaotai_signal_take(&closing, 2000));
        assert(hold_cancel && !live_local_sound_idle());
#if defined(SOUND_TEST_WRAP_WAITS)
        announced = false;
        joining = true;
#else
        xiaotai_signal_give(&shutdown_wait);
#endif
        sound_worker_shutdown();
#if defined(SOUND_TEST_WRAP_WAITS)
        joining = false;
#endif
        assert(xiaotai_signal_take(&paused, 2000));
        assert(live_local_sound_idle() && closed == step && opens == closed && cancels == i + 7);
        await_count(&finished, step + i + 1U);
    }
    xiaotai_signal_deinit(&closing);
    xiaotai_signal_deinit(&shutdown_wait);
    xiaotai_signal_deinit(&paused);
    puts("sound owner, worker cancellation and idempotent status recovery passed");
    return 0;
}
#endif /* XIAOTAI_LIVE_LOCAL_UI */
