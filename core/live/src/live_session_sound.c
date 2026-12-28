// SPDX-License-Identifier: MIT
/* Sound consent and scheduling belong to the desk, not to HTTP or the UI.
 * Keep at most two PCM segments; accepted requests retain only their IDs.
 * Never replay an ambiguous upload before checking its server-side status. */
#include "live_session_internal.h"

#if LIVE_LOCAL_WORKERS
#include "live_watch.h"
#include "sound_results.h"
#include "local.h"
#include "xiaotai/identity.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"
#include <stdio.h>
#include <string.h>

enum { OFF, WARMUP, LISTENING, CAPTURING, TAIL, SUSPENDED, BACKPRESSURE, ERROR_STATE, COOLDOWN };
typedef struct {
    char request[65];
    uint64_t config, revision;
    int64_t created, due;
    sound_bytes_t pcm;
    unsigned posts, missing;
    bool upload, active;
} Segment;

static struct {
    uint32_t binding, samples;
    uint64_t login;
    xiaotai_cloud_recognition_op op;
    bool busy, refresh, online, playing, canceled, recording;
    int64_t refresh_at;
    unsigned latest, queue, spoken;
    xiaotai_ui_sound_view_t view;
    Segment slots[SOUND_TASKS];
    sound_bytes_t audio;
    sound_rows_t *rows;
} sound;

/* Revisions are never reset on a change of authorization. */
static uint64_t revision;
static uint32_t serial;

static void bump(uint64_t *n)
{
    if (!++*n) ++*n;
}

static bool current_locked(void)
{
    return g_live.registered && !g_live_variant.local_stopping && g_live.system_action != SYS_FACTORY_RESET &&
           live_snap_locked()->binding.state == XIAOTAI_UI_BOUND && sound.binding == xiaotai_identity_generation();
}

static void publish_locked(void)
{
    if (memcmp(&live_view_locked()->sound, &sound.view, sizeof sound.view)) {
        live_view_set_sound_locked(&sound.view);
    }
}

static void replace_rows(sound_rows_t *next)
{
    live_lock_acquire();
    sound_rows_t *old = sound.rows;
    /* Manual playback is scoped to a result revision. Automatic playback
     * follows item IDs, even when a later status changes the row order. */
    unsigned spoken = 0;
    if (old && next) {
        for (unsigned i = 0; i < next->count; i++) {
            const char *id = next->rows[i].item;
            if (!*id) continue;
            for (unsigned j = 0; j < old->count; j++) {
                if ((sound.spoken & (1U << j)) && !strncmp(id, old->rows[j].item, sizeof old->rows[j].item)) {
                    spoken |= 1U << i;
                    break;
                }
            }
        }
    }
    sound.spoken = spoken;
    sound.queue = 0;
    sound.rows = next;
    bump(&revision);
    sound.view.count = next ? next->count : 0;
    sound.view.results_revision = next ? revision : 0;
    sound.view.speech_available = false;
    for (unsigned i = 0; next && i < next->count; i++)
        if (next->rows[i].view.speech_ready) sound.view.speech_available = true;
    publish_locked();
    live_lock_release();
    sound_free_rows(old);
}

static xiaotai_err_t validate_row_locked(uint64_t id, uint16_t index)
{
    if (!id) return XIAOTAI_ERR_INVALID_ARG;
    if (!current_locked() || id != live_view_locked()->sound.results_revision) return XIAOTAI_ERR_INVALID_STATE;
    if (!sound.rows || index >= sound.rows->count) return XIAOTAI_ERR_NOT_FOUND;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_sound_result(uint64_t id, uint16_t index, xiaotai_ui_sound_result_t *out)
{
    if (!out || !id) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t rc = validate_row_locked(id, index);
    if (!rc) *out = sound.rows->rows[index].view;
    live_lock_release();
    return rc;
}

xiaotai_err_t xiaotai_ui_sound_text(uint64_t id, uint16_t index, uint8_t field, uint8_t label, uint16_t offset,
                                    xiaotai_ui_sound_text_t *out)
{
    if (!out || !id || field > XIAOTAI_UI_SOUND_LABEL || (field != XIAOTAI_UI_SOUND_LABEL && label))
        return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t rc = validate_row_locked(id, index);
    if (!rc) rc = sound_copy_text(&sound.rows->rows[index], field, label, offset, out);
    live_lock_release();
    return rc;
}

void live_sound_options_locked(bool *request, bool *speech, uint16_t *cooldown)
{
    *request = live_view_locked()->sound.requested;
    *speech = live_view_locked()->sound.speech_enabled;
    *cooldown = live_view_locked()->sound.cooldown_s;
}

xiaotai_err_t live_sound_check_locked(const xiaotai_ui_request_t *q)
{
    const xiaotai_ui_sound_view_t *v = &live_view_locked()->sound;
    if (q->muted >= 16 || !(v->controls & (1U << q->muted))) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (q->muted == XIAOTAI_UI_SOUND_REPLAY) {
        xiaotai_err_t rc = validate_row_locked(q->generation, q->value);
        if (rc) return rc;
        if (!sound.rows->rows[q->value].view.speech_ready) return XIAOTAI_ERR_NOT_SUPPORTED;
        if (!v->speech_enabled || !v->requested || !live_snap_locked()->online) return XIAOTAI_ERR_NOT_ALLOWED;
    }
    if (q->muted == XIAOTAI_UI_SOUND_COOLDOWN) {
        for (unsigned i = 0; i < v->option_count; i++)
            if (v->options_s[i] == q->value) return XIAOTAI_OK;
        return XIAOTAI_ERR_INVALID_ARG;
    }
    return XIAOTAI_OK;
}

static void stop_speech(void)
{
    sound.canceled = true;
    sound.queue = 0;
    sound_free_bytes(&sound.audio);
    if (sound.busy && sound.op == XIAOTAI_RECOGNITION_SPEECH) sound_worker_cancel();
    if (sound.playing) live_watch_relinquish_owner();
}

static void forget_tasks(void)
{
    stop_speech();
    sound_worker_cancel();
    for (unsigned i = 0; i < SOUND_TASKS; i++) sound_free_bytes(&sound.slots[i].pcm);
    xiaotai_identity_wipe(sound.slots, sizeof sound.slots);
    sound.latest = 0;
    sound.spoken = 0;
    replace_rows(NULL);
}

void live_sound_init_owner(bool monitor, bool speech, uint16_t cooldown)
{
    live_lock_acquire();
    memset(&sound, 0, sizeof sound);
    sound.view =
        (xiaotai_ui_sound_view_t){.requested = monitor,
                                  .speech_enabled = speech,
                                  .cooldown_s = cooldown,
                                  .remaining = -1,
                                  .options_s = {30, 60, 120},
                                  .option_count = 3,
                                  .controls = (1U << XIAOTAI_UI_SOUND_ENABLE) | (1U << XIAOTAI_UI_SOUND_COOLDOWN) |
                                              (1U << XIAOTAI_UI_SOUND_SPEECH) | (1U << XIAOTAI_UI_SOUND_REPLAY) |
                                              (1U << XIAOTAI_UI_SOUND_STOP) | (1U << XIAOTAI_UI_SOUND_REFRESH)};
    sound.binding = xiaotai_identity_generation();
    publish_locked();
    live_lock_release();
}

void live_sound_reset_owner(void)
{
    /* The owner cannot wait for HTTP or for the task to be scheduled. */
    live_local_sound_pause();
    forget_tasks();
    sound.busy = false;
}

void live_sound_revoke_owner(void)
{
    uint16_t cooldown = sound.view.cooldown_s;
    /* Revocation runs on the framework owner. Drop access now and let the
     * existing worker return asynchronously. Its old epoch and canceled
     * result must drain before a new binding can issue any request. */
    const bool pending = sound.busy;
    forget_tasks();
    live_sound_init_owner(false, false, cooldown);
    sound.busy = pending;
}

void live_sound_control_owner(const xiaotai_ui_request_t *q)
{
    switch (q->muted) {
    case XIAOTAI_UI_SOUND_ENABLE:
        sound.view.requested = q->value;
        sound.refresh = q->value;
        if (!q->value) {
            forget_tasks();
            live_watch_relinquish_owner();
        }
        break;
    case XIAOTAI_UI_SOUND_COOLDOWN:
        sound.view.cooldown_s = q->value;
        break;
    case XIAOTAI_UI_SOUND_SPEECH:
        sound.view.speech_enabled = q->value;
        if (!q->value) stop_speech();
        break;
    case XIAOTAI_UI_SOUND_REPLAY:
        stop_speech();
        sound.queue = 1U << q->value;
        break;
    case XIAOTAI_UI_SOUND_STOP:
        stop_speech();
        break;
    case XIAOTAI_UI_SOUND_REFRESH:
        sound.refresh = true;
        break;
    default:
        return;
    }
}

bool live_sound_playback_owner(void)
{
    return sound.audio.data && !sound.canceled && sound.binding == xiaotai_identity_generation();
}

bool live_sound_take_owner(uint8_t **wav, size_t *size)
{
    if (!live_sound_playback_owner()) return false;
    *wav = sound.audio.data;
    *size = sound.audio.size;
    sound.audio = (sound_bytes_t){0};
    sound.playing = true;
    return true;
}

bool live_sound_valid_owner(void)
{
    return sound.playing && !sound.canceled && sound.binding == xiaotai_identity_generation();
}

void live_sound_done_owner(xiaotai_err_t error)
{
    if (sound.playing && error && !sound.canceled) sound.view.error = error;
    sound.playing = false;
}

static unsigned queued(void)
{
    unsigned count = sound.busy && sound.op == XIAOTAI_RECOGNITION_SUBMIT;
    for (unsigned i = 0; i < SOUND_TASKS; i++) count += sound.slots[i].pcm.data != NULL;
    return count;
}

static bool selected(void)
{
    return sound.online && sound.view.requested && sound.view.allowed && sound.view.config_valid &&
           sound.binding == xiaotai_identity_generation();
}

void live_sound_submit_owner(const xiaotai_media_local_clip_t *clip)
{
    if (!selected() || !clip || !clip->pcm || clip->samples < 16000 || clip->samples > sound.samples) return;
    unsigned slot = SOUND_TASKS;
    int64_t oldest = INT64_MAX;
    for (unsigned i = 0; i < SOUND_TASKS; i++) {
        Segment *s = &sound.slots[i];
        if (!s->active && s->created < oldest) {
            oldest = s->created;
            slot = i;
        }
    }
    if (slot >= SOUND_TASKS || queued() >= 2) {
        sound.view.error = XIAOTAI_ERR_BUSY;
        return;
    }
    sound_bytes_t pcm = {.size = clip->samples * sizeof(*clip->pcm)};
    pcm.data = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, pcm.size);
    if (!pcm.data) {
        sound.view.error = XIAOTAI_ERR_NO_MEM;
        return;
    }
    memcpy(pcm.data, clip->pcm, pcm.size);
    stop_speech();
    replace_rows(NULL);
    sound.latest = slot;
    sound.spoken = 0;
    Segment *s = &sound.slots[slot];
    *s = (Segment){.active = true,
                   .upload = true,
                   .created = xiaotai_time_us(),
                   .pcm = pcm,
                   .config = sound.view.config_revision};
    snprintf(s->request, sizeof s->request, "%08x%08x%08x%08x-%llx", (unsigned)xiaotai_random(),
             (unsigned)xiaotai_random(), (unsigned)xiaotai_random(), (unsigned)xiaotai_random(),
             (unsigned long long)clip->ticket);
}

static void config_reply(const sound_reply_t *r, int64_t now)
{
    xiaotai_ui_sound_view_t *v = &sound.view;
    const xiaotai_cloud_recognition_info *info = &r->info;
    v->configured = r->rc != XIAOTAI_ERR_NOT_SUPPORTED;
    v->config_valid = !r->rc && info->config_revision >= v->config_revision &&
                      (!info->effective_enabled || (info->cap_samples >= XIAOTAI_MEDIA_CLIP_MIN_SAMPLES &&
                                                    info->cap_samples <= XIAOTAI_MEDIA_CLIP_MAX_SAMPLES));
    sound.refresh_at = now + (v->config_valid ? 60000000 : 15000000);
    if (!v->config_valid) {
        v->allowed = false;
        v->error = r->rc ? r->rc : XIAOTAI_ERR_INVALID_RESPONSE;
        return;
    }
    if (info->config_revision != v->config_revision || !info->effective_enabled) forget_tasks();
    v->config_revision = info->config_revision;
    sound.samples = info->cap_samples;
    v->remaining = info->monthly_limit > info->used ? info->monthly_limit - info->used : 0;
    v->allowed = info->effective_enabled;
    v->error = XIAOTAI_OK;
}

static void completed_segment(sound_reply_t *r, int64_t now)
{
    Segment *s = &sound.slots[r->slot];
    if (!s->active || strcmp(s->request, r->query.request_id)) return;
    const xiaotai_cloud_recognition_info *info = &r->info;
    bool upload = r->query.op == XIAOTAI_RECOGNITION_SUBMIT;
    s->due = now + 3000000;
    if (r->rc) {
        sound.view.error = r->rc;
        const xiaotai_cloud_service_request_result result =
            xiaotai_cloud_recognition_classify(r->query.op, r->rc, info->started ? info : NULL);
        if (upload) {
            if (result == XIAOTAI_CLOUD_SERVICE_REQUEST_RETRYABLE && s->posts < 3)
                s->upload = true;
            else if (result != XIAOTAI_CLOUD_SERVICE_REQUEST_UNCONFIRMED) {
                s->active = false;
                sound.view.allowed = false;
                sound.refresh_at = now + 10000000;
                return;
            }
            s->pcm = r->pcm;
            r->pcm = (sound_bytes_t){0};
        } else if (result == XIAOTAI_CLOUD_SERVICE_REQUEST_NOT_FOUND && s->pcm.data && ++s->missing >= 2 && s->posts < 3 &&
                   s->config == sound.view.config_revision && selected()) {
            /* Same request ID, only after two negative lookups. */
            s->upload = true;
        }
        return;
    }
    sound_free_bytes(&s->pcm);
    if (info->status_revision < s->revision) return;
    s->revision = info->status_revision;
    s->active = !info->terminal;
    s->due = now + 1500000;
    if (r->slot != sound.latest) return;
    sound.view.error = 0;
    if (!sound.rows || r->rows) {
        replace_rows(r->rows);
        r->rows = NULL;
    }
    if (sound.view.speech_enabled && sound.rows) {
        for (unsigned i = 0; i < sound.rows->count; i++)
            if (sound.rows->rows[i].view.speech_ready && !(sound.spoken & (1U << i))) sound.queue |= 1U << i;
    }
    if (info->terminal) sound.refresh = true;
}

static void complete_owner(int64_t now)
{
    sound_reply_t r;
    if (!sound.busy || !sound_worker_take(&r)) return;
    sound.busy = false;
    if (!r.canceled && r.query.id.epoch == sound.binding && sound.binding == xiaotai_identity_generation()) {
        if (r.rc == XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND) {
            live_report_revocation(sound.login);
            sound.online = false;
        } else if (r.query.op == XIAOTAI_RECOGNITION_CONFIG)
            config_reply(&r, now);
        else if (r.query.op == XIAOTAI_RECOGNITION_SPEECH) {
            if (r.rc)
                sound.view.error = r.rc;
            else if (!sound.canceled && sound.view.speech_enabled && selected() && r.slot == sound.latest) {
                sound.audio = r.wav;
                r.wav = (sound_bytes_t){0};
            }
        } else
            completed_segment(&r, now);
    }
    sound_reply_dispose(&r);
}

static bool start(xiaotai_cloud_recognition_query *q, unsigned slot, sound_bytes_t *pcm)
{
    live_lock_acquire();
    xiaotai_cloud_service_session *cs = current_locked() && live_snap_locked()->online ? g_live.cloud_session : NULL;
    const uint64_t login = g_live_variant.login;
    live_lock_release();
    if (!cs || serial == UINT32_MAX || sound.busy) return false;
    q->id = (xiaotai_cloud_recognition_id){sound.binding, ++serial};
    xiaotai_err_t rc = sound_worker_start(cs, q, slot, pcm);
    if (rc) {
        sound.view.error = rc;
        return false;
    }
    sound.busy = true;
    sound.login = login;
    sound.op = q->op;
    return true;
}

static bool download(void)
{
    if (!sound.rows || !sound.queue || !sound.view.speech_enabled || sound.playing || sound.audio.data ||
        sound.recording || !selected())
        return false;
    for (unsigned i = 0; i < sound.rows->count; i++) {
        if (!(sound.queue & (1U << i)) || !sound.rows->rows[i].view.speech_ready) continue;
        xiaotai_cloud_recognition_query q = {.op = XIAOTAI_RECOGNITION_SPEECH};
        memcpy(q.request_id, sound.slots[sound.latest].request, sizeof q.request_id);
        memcpy(q.item_id, sound.rows->rows[i].item, sizeof q.item_id);
        if (!start(&q, sound.latest, NULL)) return false;
        sound.canceled = false;
        sound.queue &= ~(1U << i);
        sound.spoken |= 1U << i;
        return true;
    }
    return false;
}

static void schedule(int64_t now, bool admitted)
{
    if (!sound.online || sound.busy) return;
    if (sound.refresh || (sound.view.requested && now >= sound.refresh_at)) {
        xiaotai_cloud_recognition_query q = {.op = XIAOTAI_RECOGNITION_CONFIG};
        if (start(&q, 0, NULL)) sound.refresh = false;
        return;
    }
    if (!sound.view.requested) return;
    if (admitted && !queued() && download()) return;
    for (unsigned i = 0; i < SOUND_TASKS; i++) {
        Segment *s = &sound.slots[i];
        if (!s->active || now < s->due) continue;
        if (now - s->created > 180000000 || (s->upload && s->config != sound.view.config_revision)) {
            sound_free_bytes(&s->pcm);
            s->active = false;
            sound.view.error = XIAOTAI_ERR_TIMEOUT;
            continue;
        }
        if (s->upload && (!admitted || !selected())) continue;
        xiaotai_cloud_recognition_query q = {.op =
                                                 s->upload ? XIAOTAI_RECOGNITION_SUBMIT : XIAOTAI_RECOGNITION_STATUS,
                                             .config_revision = s->upload ? s->config : 0};
        memcpy(q.request_id, s->request, sizeof q.request_id);
        if (start(&q, i, s->upload ? &s->pcm : NULL) && s->upload) {
            s->upload = false;
            ++s->posts;
            s->missing = 0;
        }
        return;
    }
}

void live_sound_tick_owner(bool admitted, live_watch_config_t *cfg)
{
    live_lock_acquire();
    const bool online = current_locked() && live_snap_locked()->online;
    live_lock_release();
    if (!online && sound.online) {
        forget_tasks();
        sound.view.config_valid = sound.view.allowed = false;
        sound.view.remaining = -1;
        sound.refresh_at = 0;
    }
    sound.online = online;
    if (!admitted && (sound.playing || sound.audio.data || (sound.busy && sound.op == XIAOTAI_RECOGNITION_SPEECH)))
        stop_speech();
    int64_t now = xiaotai_time_us();
    complete_owner(now);
    schedule(now, admitted);
    sound.view.enabled = selected();
    if (admitted && selected() && queued() < 2) {
        cfg->samples = sound.samples;
        cfg->holdoff = sound.view.cooldown_s * 1000U;
    }
}

void live_sound_publish_owner(const live_watch_status_t *path, bool admitted)
{
    xiaotai_ui_sound_view_t *v = &sound.view;
    bool running = admitted && path->config.samples && selected() && !path->error;
    v->running = v->detector_ready = running;
    v->speech_playing = sound.playing && !sound.canceled;
    v->pending = queued();
    v->active = 0;
    for (unsigned i = 0; i < SOUND_TASKS; i++)
        if (sound.slots[i].active) ++v->active;
    v->cooldown_ms = running ? path->local.remaining_ms : 0;
    uint64_t samples = running ? path->local.samples : 0;
    v->preroll_ms = samples < 80000 ? (uint32_t)(samples / 16) : 5000;
    sound.recording = running && path->local.recording;
    v->state = !v->requested             ? OFF
               : !admitted               ? SUSPENDED
               : v->pending >= 2         ? BACKPRESSURE
               : path->error || v->error ? ERROR_STATE
               : !running                ? WARMUP
               : sound.recording         ? CAPTURING
               : v->cooldown_ms          ? COOLDOWN
                                         : LISTENING;
    live_lock_acquire();
    publish_locked();
    live_lock_release();
}
#endif
