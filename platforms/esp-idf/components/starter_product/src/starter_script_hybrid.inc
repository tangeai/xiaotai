/* Plan B Generic 2D Scene Runtime Adapter:
 * - Low-frequency single-lane Lua logic (8 Hz idle / 5 Hz call, urgent wake on touch/mic)
 * - Per-frame pure-C host interpolation + rendering (zero Lua VM in render path)
 * - Immediate-feedback hooks (<33 ms visible touch feedback), zero canceled inputs,
 *   never retires/reopens VM or exits to load-failed on a late Lua tick. */
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
#include "esp_mac.h"

extern const uint8_t scene2d_pack_start[] asm("_binary_aquarium_sprites_bin_start");
extern const uint8_t scene2d_pack_end[] asm("_binary_aquarium_sprites_bin_end");

static uint64_t s_scene2d_log_us;
static uint32_t s_scene2d_log_frames;
static uint32_t s_scene2d_window_gap_max_us;
static uint64_t s_scene2d_window_dirty_px;
static uint32_t s_scene2d_reopens;
static uint32_t s_scene2d_reopen_fails;
static uint64_t s_scene2d_reopen_backoff_until_us;
static uint16_t *s_scene2d_fb_pixels;
static uint16_t *s_scene2d_fb_bg;
static scene2d_fb_t s_scene2d_fb;
static EXT_RAM_BSS_ATTR scene2d_pack_t s_scene2d_pack;
static bool s_scene2d_fb_has_prev;

static uint32_t scene2d_device_seed(void)
{
    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) return 1U;
    uint32_t h = 2166136261U;
    for (unsigned i = 0; i < 6U; ++i) {
        h ^= mac[i];
        h *= 16777619U;
    }
    return h;
}

static bool scene2d_ensure_fb(int16_t w, int16_t h)
{
    if (w <= 0 || h <= 0) return false;
    if (s_scene2d_fb_pixels && s_scene2d_fb_bg &&
        s_scene2d_fb.width == w && s_scene2d_fb.height == h)
        return true;
    heap_caps_free(s_scene2d_fb_pixels);
    heap_caps_free(s_scene2d_fb_bg);
    s_scene2d_fb_pixels = NULL;
    s_scene2d_fb_bg = NULL;
    const size_t bytes = (size_t)w * (size_t)h * sizeof(uint16_t);
    const unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    s_scene2d_fb_pixels = heap_caps_malloc(bytes, caps);
    s_scene2d_fb_bg = heap_caps_malloc(bytes, caps);
    if (!s_scene2d_fb_pixels || !s_scene2d_fb_bg) {
        heap_caps_free(s_scene2d_fb_pixels);
        heap_caps_free(s_scene2d_fb_bg);
        s_scene2d_fb_pixels = s_scene2d_fb_bg = NULL;
        scene2d_fb_init(&s_scene2d_fb, NULL, NULL, 0, 0, true);
        return false;
    }
    scene2d_fb_init(&s_scene2d_fb, s_scene2d_fb_pixels, s_scene2d_fb_bg, w, h,
#if defined(CONFIG_LV_COLOR_16_SWAP) && CONFIG_LV_COLOR_16_SWAP
                    true
#else
                    false
#endif
    );
    s_scene2d_fb_has_prev = false;
    return true;
}

static void scene2d_seed_package_tracks(const lua_app_checkpoint_t *initial)
{
    scene2d_init(&s_scene2d, SCENE2D_IDLE_TICK_MS, SCENE2D_BUSY_TICK_MS);
    /* Data-driven binding for the bundled SCN1 checkpoint package word slots. */
    scene2d_bind_word_track(&s_scene2d, 0, 54, 2, 55, 38, 14, 360, 154);
    scene2d_bind_word_track(&s_scene2d, 1, 56, 38, 57, 38, 14, 360, 154);
    scene2d_bind_word_clock(&s_scene2d, 4, 8, 10, 450U);
    scene2d_register_hook(&s_scene2d, &(scene2d_feedback_hook_t){
        .kind = SCENE2D_HOOK_SPAWN_AT_TOUCH, .ttl_ms = 450U,
    });
    scene2d_commit_words(&s_scene2d, initial, 0);
    s_scene2d_log_us = 0;
    s_scene2d_log_frames = 0;
    s_scene2d_window_gap_max_us = 0;
    s_scene2d_window_dirty_px = 0;
    s_scene2d_reopens = 0;
    s_scene2d_reopen_fails = 0;
    s_scene2d_reopen_backoff_until_us = 0;
    scene2d_fb_invalidate(&s_scene2d_fb);
    s_scene2d_fb_has_prev = false;
    const size_t pack_bytes = (size_t)(scene2d_pack_end - scene2d_pack_start);
    const bool rgb_swap =
#if defined(CONFIG_LV_COLOR_16_SWAP) && CONFIG_LV_COLOR_16_SWAP
        true;
#else
        false;
#endif
    if (scene2d_pack_load(&s_scene2d_pack, scene2d_pack_start, pack_bytes, rgb_swap)) {
        const uint32_t seed = scene2d_device_seed();
        scene2d_pack_set_seed(&s_scene2d_pack, seed);
        ESP_LOGI(TAG, "script-scene2d-pack loaded bytes=%zu seed=0x%08" PRIx32 " variant=%u species=%u",
                 pack_bytes, seed, (unsigned)(seed % s_scene2d_pack.variant_count), (unsigned)(seed % 3U));
    }
    if (s_canvas) {
        int16_t cw = (int16_t)lv_obj_get_width(s_canvas);
        int16_t ch = (int16_t)lv_obj_get_height(s_canvas);
        if (cw <= 0 || ch <= 0) { cw = LUA_APP_WIDTH; ch = LUA_APP_HEIGHT; }
        if (scene2d_ensure_fb(cw, ch)) {
            scene2d_dirty_list_t first_dirty = {0};
            if (s_scene2d_pack.valid) {
                scene2d_fb_render_pack_dirty(&s_scene2d_fb, &s_scene2d_pack, initial, 0, &first_dirty);
            } else {
                scene2d_fb_render_dirty(&s_scene2d_fb, NULL, &s_frames[s_front], &first_dirty);
            }
            s_scene2d_fb_has_prev = true;
        }
    }
}

static void scene2d_log_periodic_stats(uint64_t now)
{
    if (!s_scene2d_log_us) {
        s_scene2d_log_us = now;
        s_scene2d_log_frames = s_scene2d.host_frames;
        s_scene2d_window_gap_max_us = 0;
        s_scene2d_window_dirty_px = 0;
        return;
    }
    const uint64_t elapsed_us = now - s_scene2d_log_us;
    if (elapsed_us < 10000000ULL) return;
    const uint32_t df = s_scene2d.host_frames - s_scene2d_log_frames;
    const uint32_t fps_x10 = (uint32_t)(((uint64_t)df * 10000000ULL) / elapsed_us);
    const uint64_t full_px = (uint64_t)(s_scene2d_fb.width > 0 ? s_scene2d_fb.width : LUA_APP_WIDTH) *
                             (uint64_t)(s_scene2d_fb.height > 0 ? s_scene2d_fb.height : LUA_APP_HEIGHT);
    const uint32_t dirty_pct_x10 = (df && full_px)
        ? (uint32_t)((s_scene2d_window_dirty_px * 1000ULL) / ((uint64_t)df * full_px))
        : 0U;
    const unsigned int_caps = MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL;
    const unsigned ps_caps = MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM;
    ESP_LOGI(TAG, "script-scene2d-stats steps=%" PRIu32 " fps=%u.%u gap-max-us=%" PRIu32
             " draw-max-us=%" PRIu32 " dirty-pct=%u.%u dirty-px=%" PRIu32 " full-fb=%" PRIu32
             " lua-commits=%" PRIu32 " lua-late=%" PRIu32
             " reopens=%" PRIu32 " reopen-fails=%" PRIu32
             " lua-cpu-max-us=%" PRIu32 " cpu-missing=%" PRIu32
             " phase=%u mic=%u state0=%" PRId32 " state1=%" PRId32
             " internal-free=%zu internal-largest=%zu internal-min=%zu psram-free=%zu",
             s_steps, (unsigned)(fps_x10 / 10U), (unsigned)(fps_x10 % 10U),
             s_scene2d_window_gap_max_us, s_frame_profile.draw_max_us,
             (unsigned)(dirty_pct_x10 / 10U), (unsigned)(dirty_pct_x10 % 10U),
             s_scene2d_fb.last_dirty_pixels, s_scene2d_fb.full_fallbacks,
             s_scene2d.lua_commits, s_scene2d.lua_late_discards,
             s_scene2d_reopens, s_scene2d_reopen_fails,
             s_frame_profile.cpu_max_us, s_frame_profile.missing,
             (unsigned)s_input.phase, (unsigned)s_input.mic, s_words[0], s_words[1],
             heap_caps_get_free_size(int_caps), heap_caps_get_largest_free_block(int_caps),
             heap_caps_get_minimum_free_size(int_caps), heap_caps_get_free_size(ps_caps));
    s_scene2d_log_us = now;
    s_scene2d_log_frames = s_scene2d.host_frames;
    s_scene2d_window_gap_max_us = 0;
    s_scene2d_window_dirty_px = 0;
}

static void scene2d_render_host_frame(uint64_t now)
{
    if (!s_has_frame || s_script_paused || !s_scene2d.initialized) return;
    if (s_scene2d.last_host_frame_us && now - s_scene2d.last_host_frame_us < SCENE2D_HOST_MIN_FRAME_US)
        return;
    const uint32_t now_ms = (uint32_t)(((now - s_started_us) / 1000U) % INT32_MAX);
    lua_app_checkpoint_t interp;
    scene2d_synthesize_words(&s_scene2d, now_ms, &interp);
    if (s_channel && s_channel->present_words) s_channel->present_words(&interp);

    app_frame_t *old = &s_frames[s_front], *next = &s_frames[s_front ^ 1U];
    *next = (app_frame_t){0};
    const uint64_t draw_start = now_us(NULL);
    int16_t cw = (int16_t)lv_obj_get_width(s_canvas);
    int16_t ch = (int16_t)lv_obj_get_height(s_canvas);
    if (cw <= 0 || ch <= 0) { cw = LUA_APP_WIDTH; ch = LUA_APP_HEIGHT; }
    if (s_scene2d_pack.valid && scene2d_ensure_fb(cw, ch)) {
        scene2d_dirty_list_t dirty = {0};
        scene2d_fb_render_pack_dirty(&s_scene2d_fb, &s_scene2d_pack, &interp, now_ms, &dirty);
        s_scene2d_fb_has_prev = true;
        s_scene2d_window_dirty_px += dirty.dirty_pixels;
        if (dirty.full_redraw) {
            lv_obj_invalidate(s_canvas);
        } else if (dirty.count > 0) {
            lv_area_t canvas;
            lv_obj_get_coords(s_canvas, &canvas);
            for (unsigned i = 0; i < dirty.count; ++i) {
                lv_area_t area = {
                    .x1 = (lv_coord_t)(canvas.x1 + dirty.rects[i].x1),
                    .y1 = (lv_coord_t)(canvas.y1 + dirty.rects[i].y1),
                    .x2 = (lv_coord_t)(canvas.x1 + dirty.rects[i].x2),
                    .y2 = (lv_coord_t)(canvas.y1 + dirty.rects[i].y2),
                };
                lv_obj_invalidate_area(s_canvas, &area);
            }
        }
    } else {
        if (!script_scene_render(&s_checkpoint_plan, &interp, &s_input, next)) return;
        if (scene2d_ensure_fb(cw, ch)) {
            scene2d_dirty_list_t dirty = {0};
            scene2d_fb_render_dirty(&s_scene2d_fb, s_scene2d_fb_has_prev ? old : NULL, next, &dirty);
            s_scene2d_fb_has_prev = true;
            s_scene2d_window_dirty_px += dirty.dirty_pixels;
            if (dirty.full_redraw) {
                lv_obj_invalidate(s_canvas);
            } else if (dirty.count > 0) {
                lv_area_t canvas;
                lv_obj_get_coords(s_canvas, &canvas);
                for (unsigned i = 0; i < dirty.count; ++i) {
                    lv_area_t area = {
                        .x1 = (lv_coord_t)(canvas.x1 + dirty.rects[i].x1),
                        .y1 = (lv_coord_t)(canvas.y1 + dirty.rects[i].y1),
                        .x2 = (lv_coord_t)(canvas.x1 + dirty.rects[i].x2),
                        .y2 = (lv_coord_t)(canvas.y1 + dirty.rects[i].y2),
                    };
                    lv_obj_invalidate_area(s_canvas, &area);
                }
            }
        } else {
            invalidate_frame_diff(old, next);
        }
    }
    const uint64_t draw_done = now_us(NULL);
    const uint32_t draw_us = (uint32_t)(draw_done - draw_start);
    if (draw_us > s_frame_profile.draw_max_us) s_frame_profile.draw_max_us = draw_us;
    s_front ^= 1U;
    ++s_steps;
    ++s_scene2d.host_frames;
    if (s_scene2d.last_host_frame_us) {
        const uint32_t gap = (uint32_t)(draw_done - s_scene2d.last_host_frame_us);
        if (gap > s_scene2d.host_commit_gap_max_us) s_scene2d.host_commit_gap_max_us = gap;
        if (gap > s_scene2d_window_gap_max_us) s_scene2d_window_gap_max_us = gap;
    }
    s_scene2d.last_host_frame_us = draw_done;
    sample_complete_frame(now);
    scene2d_log_periodic_stats(draw_done);
}

static void scene2d_receive_lua_tick(uint64_t now)
{
    script_frame_job_t *job = &s_frame_job;
    const uint32_t session = starter_runtime_status_snapshot().session_generation;
    const script_frame_scope_t current = {
        s_frame_sequence, s_script_entry, s_cached[s_route].generation, session
    };
    const lua_app_result_t result = s_frame_result.result;
    const script_frame_timing_t *timing = &s_frame_result.timing;
    const script_frame_scope_t *received = &s_frame_result.scope;
    const bool same_result = received->sequence == job->scope.sequence &&
        received->entry == job->scope.entry && received->package == job->scope.package &&
        received->session == job->scope.session;
    const bool scope_ok = same_result && frame_scope_current() &&
        current.entry == job->scope.entry && current.package == job->scope.package &&
        current.session == job->scope.session && current.sequence == job->scope.sequence;
    const bool on_time = now < script_frame_commit_deadline(job->deadline);
    const lua_app_input_t *input = &job->input;
    const lua_app_request_t request = s_prepared_frame.request;
    const bool same_touch = checkpoint_touch_current();
    const bool same_intent = input->intent == s_input.intent;
    const bool same_consent = input->consent == s_input.consent;
    const bool mixed = request.ticket && s_prepared_frame.send;
    const bool cpu_ok = timing->has_cpu && timing->cpu_us <= SCENE2D_LUA_CPU_US;

    if (scope_ok && !s_script_paused && result == LUA_APP_OK && on_time && cpu_ok &&
        same_touch && same_intent && same_consent && !mixed &&
        script_checkpoint_commit(&s_checkpoint_input, s_frame_result.scope, current, now_us(NULL),
                                 &s_checkpoint_proposal, &s_checkpoint_scene, &s_prepared_frame)) {
        const uint32_t now_ms = (uint32_t)(((now - s_started_us) / 1000U) % INT32_MAX);
        scene2d_commit_words(&s_scene2d, &s_checkpoint_scene, now_ms);
        record_worker_profile(now);
        record_cpu_sample(true, timing->cpu_us);
        if (timing->wall_us > s_max_step_us) s_max_step_us = timing->wall_us;
        const uint32_t age = (uint32_t)(now - job->queued);
        if (age > s_frame_profile.publish_max_us) s_frame_profile.publish_max_us = age;
        s_wall_streak = 0;

        if (job->has_touch) {
            script_host_touch_t consumed;
            (void)script_host_take_touch(&s_touch_queue, &consumed);
        }
        if (input->intent && input->intent != LUA_APP_MUTE && input->intent != LUA_APP_UNMUTE) {
            s_last_consent = (lua_app_request_t){.action = input->intent, .handle = input->consent};
            if (input->intent == LUA_APP_INVITE) s_dispatched_invite = input->consent;
        }
        s_input.intent = LUA_APP_NO_ACTION;
        s_input.consent = 0;
        s_input.key = s_input.platform_event = 0;
        memcpy(s_words, s_prepared_frame.state, sizeof(s_words));
        checkpoint(now, false);

        if (request.ticket) {
            const esp_err_t offered = frame_effects_current() && s_channel && s_channel->control_until
                ? s_channel->control_until(&request, checkpoint_rtc_scope(current), job->deadline)
                : ESP_ERR_INVALID_STATE;
            s_input.receipt = request.ticket;
            s_input.receipt_status = offered == ESP_OK ? SCRIPT_HOST_SUBMITTED
                : (offered == ESP_ERR_INVALID_STATE ? SCRIPT_HOST_STALE : SCRIPT_HOST_BUSY);
            if (offered != ESP_OK)
                (void)script_checkpoint_receipt(&s_checkpoint_input, current, SCRIPT_CHECKPOINT_RTC,
                                                request.ticket, false);
        }
        if (s_prepared_frame.send) {
            const esp_err_t offered = frame_effects_current() && s_channel && s_channel->offer
                ? s_channel->offer(s_program.id, s_prepared_frame.message, checkpoint_rtc_scope(current), job->deadline)
                : ESP_ERR_INVALID_STATE;
            s_next_send_us = now + SCRIPT_SEND_US;
            (void)offered;
            (void)script_checkpoint_receipt(&s_checkpoint_input, current, SCRIPT_CHECKPOINT_MESSAGE, 0, false);
        }
    } else {
        /* Late, over-budget, or stale Lua tick: discard uncommitted proposal
         * without canceling user touch/mic input, without exiting the page.
         * If the Lua VM was closed by a hook expiry, step_checkpoint_worker
         * transparently reopens it on the next tick (with backoff on failure). */
        (void)script_checkpoint_discard_unsent(&s_checkpoint_input, job->scope);
        if (timing->reopened) {
            if (!s_frame_result.vm_closed) {
                ++s_scene2d_reopens;
                s_scene2d_reopen_backoff_until_us = 0;
                ESP_LOGI(TAG, "script-scene2d-reopen ok count=%" PRIu32 " wall-us=%" PRIu64 " cpu-us=%" PRIu64,
                         s_scene2d_reopens, timing->reopen_wall_us, timing->reopen_cpu_us);
            } else {
                ++s_scene2d_reopen_fails;
                s_scene2d_reopen_backoff_until_us = now + 500000ULL;
                ESP_LOGW(TAG, "script-scene2d-reopen failed=%d count=%" PRIu32 " wall-us=%" PRIu64,
                         (int)result, s_scene2d_reopen_fails, timing->reopen_wall_us);
            }
        } else if (s_frame_result.vm_closed) {
            ESP_LOGW(TAG, "script-scene2d-vm-closed result=%d expiry=%u wall-us=%" PRIu64 " cpu-us=%" PRIu64,
                     (int)result, (unsigned)timing->expiry, timing->wall_us, timing->cpu_us);
        }
        ++s_scene2d.lua_late_discards;
        ++s_wall_drops;
        record_worker_profile(now);
    }
    atomic_store(&s_loader, SCRIPT_LOADER_ACTIVE);
}

static bool scene2d_hybrid_step(void)
{
    const uint64_t now = now_us(NULL);
    const unsigned stage = atomic_load(&s_loader);
    if (stage == SCRIPT_FRAME_READY) {
        scene2d_receive_lua_tick(now);
    } else if (stage == SCRIPT_FRAME_QUEUED && now >= script_frame_commit_deadline(s_frame_job.deadline) &&
               atomic_compare_exchange_strong(&s_loader, &(unsigned){SCRIPT_FRAME_QUEUED}, SCRIPT_LOADER_ACTIVE)) {
        (void)script_checkpoint_discard_unsent(&s_checkpoint_input, s_frame_job.scope);
        ++s_scene2d.lua_late_discards;
        ++s_wall_drops;
    }

    /* Always render the next smooth C-host frame independent of Lua worker state. */
    scene2d_render_host_frame(now_us(NULL));

    /* Settle any pending RTC receipt and schedule the next low-frequency Lua tick. */
    if (atomic_load(&s_loader) == SCRIPT_LOADER_ACTIVE) {
        const uint64_t t = now_us(NULL);
        bool applied;
        if ((s_checkpoint_input.awaiting & SCRIPT_CHECKPOINT_RTC) &&
            t < s_checkpoint_input.deadline &&
            starter_runtime_aquarium_script_receipt(checkpoint_rtc_scope(s_checkpoint_input.input_scope),
                s_checkpoint_input.request_ticket, &applied) &&
            script_checkpoint_receipt(&s_checkpoint_input, s_checkpoint_input.input_scope,
                SCRIPT_CHECKPOINT_RTC, s_checkpoint_input.request_ticket, applied))
            s_input.receipt_status = applied ? SCRIPT_HOST_OK : SCRIPT_HOST_STALE;
        const unsigned awaiting = s_checkpoint_input.awaiting;
        if (script_checkpoint_retire(&s_checkpoint_input, t) &&
            (awaiting & SCRIPT_CHECKPOINT_RTC) && s_input.receipt == s_checkpoint_input.request_ticket &&
            s_input.receipt_status == SCRIPT_HOST_SUBMITTED)
            s_input.receipt_status = SCRIPT_HOST_OUTCOME_UNKNOWN;
        s_pause_pending = false;

        if (s_checkpoint_input.phase == SCRIPT_CHECKPOINT_EMPTY && !s_script_paused &&
            (!s_scene2d_reopen_backoff_until_us || t >= s_scene2d_reopen_backoff_until_us)) {
            const bool has_urgent = s_touch_queue.count != 0 || s_input.intent != LUA_APP_NO_ACTION;
            const bool busy_mode = s_input.phase == AQUARIUM_ACTIVE;
            if (scene2d_lua_due(&s_scene2d, t, busy_mode, has_urgent)) {
                s_scene2d.last_lua_submit_us = t;
                queue_steady_frame(t);
            }
        }
    }
    return s_has_frame;
}

#endif
