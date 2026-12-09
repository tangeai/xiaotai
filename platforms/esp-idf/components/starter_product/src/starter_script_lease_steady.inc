/* UI-side dual-slot lease admission, retirement, single-settlement, and
 * retained-frame pause fallback for CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM. */
#ifdef CONFIG_STARTER_SCRIPT_DUAL_LEASE

static bool lease_touch_matches(const script_lease_lane_meta_t *meta)
{
    if (!meta->has_touch) return true;
    if (!s_touch_queue.count) return false;
    const script_host_touch_t a = meta->touch, b = s_touch_queue.items[s_touch_queue.head];
    return a.kind == b.kind && a.id == b.id && a.x == b.x && a.y == b.y && a.click == b.click;
}

static lua_app_input_t lease_build_authority(const script_lease_lane_meta_t *meta,
                                             const lua_app_input_t *submitted)
{
    lua_app_input_t auth = s_input;
    auth.authorized = s_channel && s_channel->control && s_channel->session;
    if (auth.authorized) s_channel->session(&auth);
    auth.lifecycle = s_script_paused ? SCRIPT_PAUSE : submitted->lifecycle;
    auth.x = auth.y = -1;
    auth.gesture = 0;
    const bool input_enabled = !auth.authorized || auth.phase == 0 || auth.phase == 4;
    if (meta->has_touch && lease_touch_matches(meta)) {
        auth.gesture = meta->touch.kind;
        if (meta->touch.click && input_enabled) {
            auth.x = meta->touch.x;
            auth.y = meta->touch.y;
        }
    }
    return auth;
}

static void lease_cancel_uncommitted_input(const script_lease_slot_t *slot,
                                           const script_lease_lane_meta_t *meta,
                                           uint64_t now)
{
    (void)now;
    if (meta->has_touch && lease_touch_matches(meta)) {
        script_host_touch_t expired;
        (void)script_host_take_touch(&s_touch_queue, &expired);
    }
    const lua_app_input_t *input = &slot->input;
    if (input->intent && input->intent == s_input.intent && input->consent == s_input.consent) {
        s_last_consent = (lua_app_request_t){.action = input->intent, .handle = input->consent};
        if (input->intent == LUA_APP_INVITE) s_dispatched_invite = input->consent;
        s_input.intent = LUA_APP_NO_ACTION;
        s_input.consent = 0;
        s_input.receipt = slot->scope.sequence;
        s_input.receipt_status = SCRIPT_HOST_STALE;
    }
    if ((meta->has_touch && meta->touch.click) || input->intent)
        ESP_LOGW(TAG, "script-lease-input-canceled seq=%" PRIu32 " entry=%" PRIu32 " reason=deadline",
                 slot->scope.sequence, slot->scope.entry);
}

static bool lease_enter_degraded_pause(const char *reason)
{
    if (!s_script_degraded_paused) {
        s_script_degraded_paused = true;
        ++s_lease_degraded_entries;
        ESP_LOGW(TAG, "script-lease-paused-retained-frame reason=%s retirements=%" PRIu32,
                 reason, s_lease_retirements);
    }
    return s_has_frame;
}

static bool lease_frame_effects_current(const script_lease_slot_t *slot)
{
    return starter_runtime_status_snapshot().session_generation == slot->scope.session &&
        (!s_channel || !s_channel->current || s_channel->current(&slot->input)) &&
        now_us(NULL) < slot->deadline;
}

static void lease_record_timing(const script_lease_slot_t *slot, const script_lease_lane_meta_t *meta,
                                uint64_t now, bool published)
{
    const script_frame_timing_t *timing = &slot->timing;
    const uint32_t age = now >= meta->queued ? (uint32_t)(now - meta->queued) : 0;
    const uint32_t queue = meta->started >= meta->queued ? (uint32_t)(meta->started - meta->queued) : 0;
    if (queue > s_frame_profile.queue_max_us) s_frame_profile.queue_max_us = queue;
    const unsigned ready = atomic_load(&meta->released);
    if (ready && ready - 1 > s_frame_profile.ready_max_us) s_frame_profile.ready_max_us = ready - 1;
    if (age > s_frame_profile.receive_max_us) s_frame_profile.receive_max_us = age;
    if (timing->wall_us > s_max_attempt_us) s_max_attempt_us = timing->wall_us;

    const bool valid = timing->has_cpu && (!meta->render_only || meta->business_has_cpu);
    const uint64_t total = (meta->render_only ? meta->business_cpu_us : 0) + timing->cpu_us;
    const uint64_t wall = (meta->render_only ? meta->business_wall_us : 0) + timing->wall_us;
    if (wall > s_frame_profile.checkpoint_wall_max_us) s_frame_profile.checkpoint_wall_max_us = wall;
    if (valid) {
        ++s_frame_profile.checkpoint_samples;
        if (total > s_frame_profile.checkpoint_cpu_max_us) s_frame_profile.checkpoint_cpu_max_us = total;
        if (total >= SCRIPT_PRESSURE_CPU_US) ++s_frame_profile.checkpoint_pressure_frames;
        record_cpu_pressure(total);
    } else {
        ++s_frame_profile.checkpoint_missing;
    }
    if (published) {
        record_cpu_sample(valid, total);
        if (wall > s_max_step_us) s_max_step_us = wall;
        if (age > s_frame_profile.publish_max_us) s_frame_profile.publish_max_us = age;
    }
}

static bool lease_service_steady_frame(void)
{
    if (s_touch_overflow) return stop_steady_frame("click-queue-full");
    if (!script_lease_is_active(&s_lease_pool)) {
        if (s_script_degraded_paused && script_lease_has_free_slot(&s_lease_pool)) {
            s_script_degraded_paused = false;
            ESP_LOGI(TAG, "script-lease-resumed retirements=%" PRIu32, s_lease_retirements);
        }
        return s_has_frame;
    }
    const script_lease_t lease = s_lease_pool.active;
    const script_lease_slot_t *slot = &s_lease_slots[lease.slot];
    const script_lease_lane_meta_t *meta = &s_lease_meta[lease.slot];
    const uint64_t now = now_us(NULL);
    const uint32_t session = starter_runtime_status_snapshot().session_generation;
    const script_frame_scope_t live = {
        s_frame_sequence, s_script_entry, s_cached[s_route].generation, session
    };

    if (s_lease_active_render) {
        app_frame_t rendered = {0};
        const script_lease_result_t res = script_lease_receive_render(
            &s_lease_pool, lease, live, now, &rendered);
        if (res == SCRIPT_LEASE_PENDING) return s_has_frame;
        s_lease_active_render = false;
        if (res == SCRIPT_LEASE_COMMITTED) {
            app_frame_t *old = &s_frames[s_front], *next = &s_frames[s_front ^ 1U];
            *next = rendered;
            const uint32_t fresh_session = starter_runtime_status_snapshot().session_generation;
            if (now_us(NULL) < script_frame_commit_deadline(slot->deadline) &&
                fresh_session == slot->scope.session && !s_script_paused) {
                invalidate_frame_diff(old, next);
                s_front ^= 1U;
                ++s_steps;
                s_wall_streak = 0;
                s_script_degraded_paused = false;
                lease_record_timing(slot, meta, now, true);
                sample_complete_frame(now);
                return true;
            }
        }
        ++s_wall_drops;
        lease_record_timing(slot, meta, now, false);
        if (!script_lease_has_free_slot(&s_lease_pool))
            return lease_enter_degraded_pause("render-slots-exhausted");
        return s_has_frame;
    }

    const lua_app_input_t authority = lease_build_authority(meta, &slot->input);
    lua_app_frame_t effects = {0};
    const script_lease_result_t res = script_lease_receive(
        &s_lease_pool, &s_checkpoint_input, lease, live, &authority, now,
        &s_checkpoint_scene, &effects);
    if (res == SCRIPT_LEASE_PENDING) return s_has_frame;

    if (res == SCRIPT_LEASE_COMMITTED) {
        s_wall_streak = 0;
        s_script_degraded_paused = false;
        if (meta->has_touch && lease_touch_matches(meta)) {
            script_host_touch_t consumed;
            (void)script_host_take_touch(&s_touch_queue, &consumed);
        }
        if (slot->input.intent) {
            s_last_consent = (lua_app_request_t){.action = slot->input.intent, .handle = slot->input.consent};
            if (slot->input.intent == LUA_APP_INVITE) s_dispatched_invite = slot->input.consent;
        }
        s_input.intent = LUA_APP_NO_ACTION;
        s_input.consent = 0;
        s_input.key = s_input.platform_event = 0;
        memcpy(s_words, effects.state, sizeof(s_words));
        checkpoint(now, false);

        if (effects.request.ticket) {
            const esp_err_t offered = lease_frame_effects_current(slot) && s_channel && s_channel->control_until
                ? s_channel->control_until(&effects.request, checkpoint_rtc_scope(live), slot->deadline)
                : ESP_ERR_INVALID_STATE;
            s_input.receipt = effects.request.ticket;
            s_input.receipt_status = offered == ESP_OK ? SCRIPT_HOST_SUBMITTED
                : (offered == ESP_ERR_INVALID_STATE ? SCRIPT_HOST_STALE : SCRIPT_HOST_BUSY);
            if (offered != ESP_OK)
                (void)script_checkpoint_receipt(&s_checkpoint_input, live, SCRIPT_CHECKPOINT_RTC,
                                                effects.request.ticket, false);
        }
        if (effects.send) {
            const esp_err_t offered = lease_frame_effects_current(slot) && s_channel && s_channel->offer
                ? s_channel->offer(s_program.id, effects.message, checkpoint_rtc_scope(live), slot->deadline)
                : ESP_ERR_INVALID_STATE;
            s_next_send_us = now + SCRIPT_SEND_US;
            (void)offered;
            (void)script_checkpoint_receipt(&s_checkpoint_input, live, SCRIPT_CHECKPOINT_MESSAGE, 0, false);
        }

        const bool business_has_cpu = slot->timing.has_cpu;
        const uint64_t spent = slot->timing.cpu_us;
        const uint64_t business_wall_us = slot->timing.wall_us;
        const uint64_t queued = meta->queued;
        const uint64_t render_deadline = slot->deadline;
        const lua_app_input_t render_input = slot->input;
        const unsigned remaining_cpu = spent < SCRIPT_WORK_CPU_US
            ? (unsigned)(SCRIPT_WORK_CPU_US - spent) : 0;
        /* Run pure-C host scene rendering (~0.5 ms, no Lua VM) directly in the
         * commit pass instead of queuing a second prio-1 worker round-trip. */
        if (business_has_cpu && remaining_cpu >= SCRIPT_SCENE_RENDER_MIN_US &&
            now_us(NULL) < script_frame_commit_deadline(render_deadline) && !s_script_paused) {
            app_frame_t *old = &s_frames[s_front], *next = &s_frames[s_front ^ 1U];
            script_frame_timing_t rtiming = {0};
            const lua_app_result_t rres = script_scene_render_bounded(
                &s_checkpoint_plan, &s_checkpoint_scene, &render_input, next,
                render_deadline, remaining_cpu, now_us, NULL, NULL, &rtiming);
            const uint32_t fresh_session = starter_runtime_status_snapshot().session_generation;
            const uint64_t total_cpu = spent + rtiming.wall_us;
            if (rres == LUA_APP_OK && total_cpu <= SCRIPT_WORK_CPU_US &&
                now_us(NULL) < script_frame_commit_deadline(render_deadline) &&
                fresh_session == live.session && !s_script_paused) {
                const uint64_t draw_start = now_us(NULL);
                invalidate_frame_diff(old, next);
                const uint32_t draw_us = (uint32_t)(now_us(NULL) - draw_start);
                if (draw_us > s_frame_profile.draw_max_us) s_frame_profile.draw_max_us = draw_us;
                s_front ^= 1U;
                ++s_steps;
                s_wall_streak = 0;
                s_script_degraded_paused = false;
                const uint64_t done = now_us(NULL);
                const uint32_t age = done >= queued ? (uint32_t)(done - queued) : 0;
                const uint64_t total_wall = business_wall_us + rtiming.wall_us;
                if (total_wall > s_frame_profile.checkpoint_wall_max_us)
                    s_frame_profile.checkpoint_wall_max_us = total_wall;
                ++s_frame_profile.checkpoint_samples;
                if (total_cpu > s_frame_profile.checkpoint_cpu_max_us)
                    s_frame_profile.checkpoint_cpu_max_us = total_cpu;
                if (total_cpu >= SCRIPT_PRESSURE_CPU_US)
                    ++s_frame_profile.checkpoint_pressure_frames;
                record_cpu_pressure(total_cpu);
                record_cpu_sample(true, total_cpu);
                if (total_wall > s_max_step_us) s_max_step_us = total_wall;
                if (age > s_frame_profile.publish_max_us) s_frame_profile.publish_max_us = age;
                if (age > s_frame_profile.receive_max_us) s_frame_profile.receive_max_us = age;
                sample_complete_frame(now);
                return true;
            }
        }
        lease_record_timing(slot, meta, now, false);
        return true;
    }

    ++s_wall_drops;
    if (res == SCRIPT_LEASE_EXPIRED_UNCOMMITTED) {
        ++s_lease_retirements;
        /* Keep user touch/mic intent intact when the worker only warmed up a
         * cold VM before entering step(); otherwise explicitly cancel it. */
        if (slot->timing.expiry != SCRIPT_EXPIRY_BEFORE_CALL)
            lease_cancel_uncommitted_input(slot, meta, now);
    }
    lease_record_timing(slot, meta, now, false);
    s_last_step_us = now;
    if (!script_lease_has_free_slot(&s_lease_pool))
        return lease_enter_degraded_pause(res == SCRIPT_LEASE_BUSY ? "slots-draining" : "slots-exhausted");
    return s_has_frame;
}

static void lease_queue_steady_frame(uint64_t now)
{
    const starter_runtime_status_t runtime = starter_runtime_status_snapshot();
    uint32_t seq = ++s_frame_sequence;
    if (!seq) seq = ++s_frame_sequence;
    const script_frame_scope_t scope = {
        seq, s_script_entry, s_cached[s_route].generation, runtime.session_generation
    };

    lua_app_input_t job_input = {0};
    bool has_touch = false;
    script_host_touch_t touch = {0};
    if (s_pause_pending) {
        job_input = (lua_app_input_t){
            .x = -1, .y = -1, .remote = -1, .lifecycle = SCRIPT_PAUSE,
            .ms = (int32_t)(((now - s_started_us) / 1000U) % INT32_MAX),
        };
        s_pause_pending = false;
    } else {
        lua_app_input_t *input = &s_input;
        input->ms = (int32_t)(((now - s_started_us) / 1000U) % INT32_MAX);
        input->remote = -1;
        input->online = s_channel && s_channel->receive(s_program.id, &input->remote);
        input->has_remote = input->online && input->remote != -1;
        input->guest = false;
        input->generation = 0;
        input->authorized = s_channel && s_channel->control && s_channel->session;
        lv_disp_t *display = lv_obj_get_disp(s_canvas);
        unsigned width = lv_obj_get_width(s_canvas), height = lv_obj_get_height(s_canvas);
        const unsigned rotation = lv_disp_get_rotation(display);
        if (!width || !height) { width = LUA_APP_WIDTH; height = LUA_APP_HEIGHT; }
        if (width != input->width || height != input->height || rotation != input->rotation) {
            ++input->layout_epoch;
            input->platform_event |= SCRIPT_EVENT_LAYOUT;
            input->width = width;
            input->height = height;
            input->rotation = rotation;
            s_pointer = (script_host_pointer_t){0};
            s_touch_queue = (script_host_input_queue_t){0};
            (void)script_host_push_touch(&s_touch_queue, (script_host_touch_t){
                .kind = SCRIPT_TOUCH_CANCEL, .id = 1
            });
        }
        input->physical_width = lv_disp_get_physical_hor_res(display);
        input->physical_height = lv_disp_get_physical_ver_res(display);
        if (input->authorized) s_channel->session(input);
        const bool input_enabled = !input->authorized || input->phase == 0 || input->phase == 4;
        if (!input_enabled && s_pointer.active) {
            s_pointer.active = false;
            s_touch_queue = (script_host_input_queue_t){0};
            (void)script_host_push_touch(&s_touch_queue, (script_host_touch_t){
                .kind = SCRIPT_TOUCH_CANCEL, .id = 1
            });
        }
        if (s_touch_queue.count) {
            touch = s_touch_queue.items[s_touch_queue.head];
            has_touch = true;
            input->gesture = touch.kind;
            input->pointer = touch.id;
            input->pointer_x = touch.x;
            input->pointer_y = touch.y;
            if (touch.click && input_enabled) { input->x = touch.x; input->y = touch.y; }
        }
        input->can_send = input->online && now >= s_next_send_us;
        job_input = *input;
        input->x = input->y = -1;
        input->gesture = 0;
    }

    job_input.allow_visual_defer = s_has_frame && !s_visual_deferred_last;
    if (s_worker_pressure >= SCRIPT_PRESSURE_STREAK && now - s_last_step_us < SCRIPT_IDLE_PRESSURE_US &&
        script_frame_input_is_quiet(&job_input)) {
        --s_frame_sequence;
        return;
    }

    /* During active TiRTC (Voicute paused on Core 0, audio busy on Core 1),
     * prefer Core 0 (lane 1); during idle (Voicute active on Core 0), prefer Core 1 (lane 0). */
    const unsigned preferred = job_input.phase == AQUARIUM_ACTIVE ? 1U : 0U;
    script_lease_t lease = {0};
    if (!script_lease_submit_preferred(&s_lease_pool, &s_checkpoint_input, scope, &job_input, now,
                                       &s_checkpoint_scene, s_words, preferred, &lease)) {
        --s_frame_sequence;
        if (!script_lease_has_free_slot(&s_lease_pool))
            (void)lease_enter_degraded_pause("submit-slots-busy");
        return;
    }

    script_lease_lane_meta_t *meta = &s_lease_meta[lease.slot];
    meta->pending_lease = lease;
    meta->render_only = false;
    meta->has_touch = has_touch;
    meta->touch = touch;
    meta->queued = now;
    meta->program = s_load_program;
    atomic_store(&meta->claimed, 0);
    atomic_store(&meta->entered, 0);
    atomic_store(&meta->returned, 0);
    atomic_store(&meta->cutoff, 0);
    atomic_store(&meta->released, 0);
    s_lease_active_render = false;
    s_input_tail[scope.sequence % SCRIPT_INPUT_TAIL] = (script_input_sample_t){
        scope.sequence, job_input.ms, s_words[1], job_input.x, job_input.y, input_flags(&job_input)
    };
    s_last_step_us = now;
    xTaskNotifyGive(s_lease_tasks[lease.slot]);
    arm_script_handoff();
}

#endif
