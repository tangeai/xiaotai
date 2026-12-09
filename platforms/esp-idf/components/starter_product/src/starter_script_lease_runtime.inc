/* Production two-slot fenced Lua worker pool for CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM.
 * Control words stay in internal DRAM; slot engines, buffers, and diagnostics stay in PSRAM. */
#ifdef CONFIG_STARTER_SCRIPT_DUAL_LEASE

#include "xiaotai_script_lease.h"

typedef struct {
    script_lease_t pending_lease;
    bool render_only;
    bool has_touch;
    script_host_touch_t touch;
    unsigned cpu_remaining;
    bool business_has_cpu;
    uint64_t business_cpu_us, business_wall_us;
    uint64_t queued, started, done;
    unsigned start_core, end_core;
    starter_script_profile_report_t clock;
    starter_script_switch_trace_t switches;
    atomic_uint claimed, entered, returned, cutoff, released;
    lua_app_package_t program;
} script_lease_lane_meta_t;

static script_lease_pool_t s_lease_pool;
static EXT_RAM_BSS_ATTR script_lease_slot_t s_lease_slots[SCRIPT_LEASE_SLOTS];
static EXT_RAM_BSS_ATTR script_lease_lane_meta_t s_lease_meta[SCRIPT_LEASE_SLOTS];
static TaskHandle_t s_lease_tasks[SCRIPT_LEASE_SLOTS];
static bool s_lease_active_render;
static bool s_script_degraded_paused;
static uint32_t s_lease_retirements, s_lease_degraded_entries;

static unsigned lane_stamp(uint64_t now, uint64_t queued)
{
    return now >= queued ? (unsigned)(now - queued) + 1U : 1U;
}

static bool lane_revoked_idx(unsigned idx)
{
    return script_lease_worker_revoked(&s_lease_pool, s_lease_meta[idx].pending_lease);
}

static bool lane_revoked_0(void) { return lane_revoked_idx(0); }
static bool lane_revoked_1(void) { return lane_revoked_idx(1); }
static bool (*const s_lane_revoked[SCRIPT_LEASE_SLOTS])(void) = { lane_revoked_0, lane_revoked_1 };

static bool lane_enter_idx(unsigned idx)
{
    script_lease_lane_meta_t *meta = &s_lease_meta[idx];
    const script_lease_slot_t *slot = &s_lease_slots[idx];
    const uint64_t cutoff = script_frame_commit_deadline(slot->deadline);
    const UBaseType_t mask = portSET_INTERRUPT_MASK_FROM_ISR();
    const uint64_t entered = now_us(NULL);
    bool admitted = entered < cutoff && !lane_revoked_idx(idx);
    if (admitted && !meta->render_only)
        admitted = checkpoint_business_can_start(entered, cutoff);
    if (admitted)
        atomic_store(&meta->entered, lane_stamp(entered, meta->queued));
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
    return admitted;
}

static bool lane_enter_0(void) { return lane_enter_idx(0); }
static bool lane_enter_1(void) { return lane_enter_idx(1); }
static bool (*const s_lane_enter[SCRIPT_LEASE_SLOTS])(void) = { lane_enter_0, lane_enter_1 };

static void lane_leave_idx(unsigned idx)
{
    script_lease_lane_meta_t *meta = &s_lease_meta[idx];
    atomic_store(&meta->returned, lane_stamp(now_us(NULL), meta->queued));
}

static void lane_leave_0(void) { lane_leave_idx(0); }
static void lane_leave_1(void) { lane_leave_idx(1); }
static void (*const s_lane_leave[SCRIPT_LEASE_SLOTS])(void) = { lane_leave_0, lane_leave_1 };

static void run_lease_business_slot(unsigned idx, script_lease_slot_t *slot,
                                    script_lease_lane_meta_t *meta, uint64_t cutoff, bool sampled)
{
    script_engine_t *engine = &slot->engine;
    if (!checkpoint_business_can_start(now_us(NULL), cutoff)) {
        slot->frame = (lua_app_frame_t){0};
        slot->result = LUA_APP_EXPIRED;
        slot->timing = (script_frame_timing_t){.expiry = SCRIPT_EXPIRY_BEFORE_CALL};
        return;
    }
    if (!sampled) {
        slot->frame = (lua_app_frame_t){0};
        slot->result = LUA_APP_CPU_TIME;
        return;
    }

    unsigned quota = SCRIPT_WORK_CPU_US;
    script_frame_timing_t reopen = {0};
    if (!engine->lua.vm) {
        script_engine_close(engine);
        const uint64_t start = now_us(NULL);
        engine->probe_cpu = starter_script_profile_us;
        engine->checkpoint_reopen_cpu_us = SCRIPT_LOAD_TOP_US;
        const lua_app_result_t opened = open_checkpoint_role(
            engine, &meta->program, LUA_APP_CHECKPOINT_BUSINESS, cutoff, s_lane_revoked[idx]);
        engine->checkpoint_reopen_cpu_us = 0;
        const uint64_t cpu = starter_script_profile_us(NULL);
        bool valid = !engine->load.cpu_missing &&
            engine->load.total_cpu_start != SCRIPT_CPU_UNAVAILABLE &&
            cpu != SCRIPT_CPU_UNAVAILABLE && cpu >= engine->load.total_cpu_start;
        for (unsigned phase = 0; phase < SCRIPT_LOAD_PHASES; ++phase)
            valid = valid && engine->load.cpu_us[phase] != SCRIPT_CPU_UNAVAILABLE;
        reopen = (script_frame_timing_t){
            .reopened = true, .reopen_has_cpu = valid,
            .reopen_cpu_us = valid ? cpu : 0, .reopen_wall_us = now_us(NULL) - start,
            .quota_us = quota,
        };
        if (opened != LUA_APP_OK || !valid) {
            script_engine_close(engine);
            slot->frame = (lua_app_frame_t){0};
            slot->result = opened != LUA_APP_OK ? opened : LUA_APP_CPU_TIME;
            reopen.has_cpu = valid;
            reopen.cpu_us = reopen.reopen_cpu_us;
            reopen.wall_us = reopen.reopen_wall_us;
            slot->timing = reopen;
            return;
        }
        /* Retain the clean newly opened VM instead of closing and thrashing if
         * reopening consumed the frame's 6 ms steady budget. The next frame
         * enters step() directly on this warm VM. */
        if (cpu + SCRIPT_SCENE_RENDER_MIN_US >= quota) {
            slot->frame = (lua_app_frame_t){0};
            slot->result = LUA_APP_EXPIRED;
            reopen.expiry = SCRIPT_EXPIRY_BEFORE_CALL;
            reopen.has_cpu = valid;
            reopen.cpu_us = reopen.reopen_cpu_us;
            reopen.wall_us = reopen.reopen_wall_us;
            slot->timing = reopen;
            return;
        }
        quota -= (unsigned)cpu;
    }

    engine->probe_cpu = starter_script_profile_us;
    engine->enter_vm = s_lane_enter[idx];
    engine->leave_vm = s_lane_leave[idx];
    engine->is_canceled = s_lane_revoked[idx];
    engine->checkpoint_cpu_us = quota;
    engine->checkpoint_retain_clean_vm = true;
    slot->result = script_engine_checkpoint_step(
        engine, &slot->input, slot->words, &slot->snapshot,
        &slot->proposal, &slot->frame, slot->deadline, &slot->timing);
    engine->enter_vm = NULL;
    engine->leave_vm = NULL;
    engine->checkpoint_retain_clean_vm = false;

    if (reopen.reopened) {
        slot->timing.reopened = true;
        slot->timing.reopen_has_cpu = reopen.reopen_has_cpu;
        slot->timing.reopen_wall_us = reopen.reopen_wall_us;
        slot->timing.reopen_cpu_us = reopen.reopen_cpu_us;
        slot->timing.wall_us += reopen.reopen_wall_us;
        if (slot->timing.has_cpu)
            slot->timing.cpu_us += reopen.reopen_cpu_us;
        else if (slot->timing.expiry == SCRIPT_EXPIRY_BEFORE_CALL) {
            slot->timing.has_cpu = reopen.reopen_has_cpu;
            slot->timing.cpu_us = reopen.reopen_cpu_us;
        }
    }
    if (slot->result == LUA_APP_OK &&
        (!slot->timing.has_cpu || slot->timing.cpu_us > SCRIPT_WORK_CPU_US))
        slot->result = LUA_APP_CPU_TIME;
}

static void script_lease_worker(void *arg)
{
    const unsigned idx = (unsigned)(uintptr_t)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const script_lease_t lease = s_lease_meta[idx].pending_lease;
        script_lease_slot_t *slot = script_lease_claim(&s_lease_pool, lease);
        if (!slot) continue;
        script_lease_lane_meta_t *meta = &s_lease_meta[idx];
        meta->started = now_us(NULL);
        meta->start_core = esp_cpu_get_core_id();
        atomic_store(&meta->claimed, lane_stamp(meta->started, meta->queued));
        slot->timing = (script_frame_timing_t){0};
        slot->result = LUA_APP_EXPIRED;
        meta->clock = (starter_script_profile_report_t){0};
        meta->switches = (starter_script_switch_trace_t){0};

        const uint64_t cutoff = script_frame_commit_deadline(slot->deadline);
        if (meta->started < cutoff && !script_lease_worker_revoked(&s_lease_pool, lease)) {
            const bool sampled = starter_script_profile_begin();
            if (sampled) starter_script_profile_trace_start();
            if (meta->render_only) {
                if (lane_enter_idx(idx)) {
                    slot->result = script_scene_render_bounded(
                        &s_checkpoint_plan, &slot->snapshot, &slot->input, &slot->frame,
                        slot->deadline, meta->cpu_remaining, now_us,
                        sampled ? starter_script_profile_us : NULL,
                        s_lane_revoked[idx], &slot->timing);
                    lane_leave_idx(idx);
                } else {
                    slot->timing.expiry = SCRIPT_EXPIRY_BEFORE_CALL;
                }
            } else {
                run_lease_business_slot(idx, slot, meta, cutoff, sampled);
            }
            if (sampled) {
                meta->clock = starter_script_profile_report();
                if (slot->result != LUA_APP_OK || slot->timing.wall_us >= 80000)
                    meta->switches = starter_script_profile_trace_snapshot();
                starter_script_profile_end();
            }
        } else {
            slot->timing.expiry = SCRIPT_EXPIRY_BEFORE_CALL;
        }

        meta->end_core = esp_cpu_get_core_id();
        meta->done = now_us(NULL);
        atomic_store(&meta->released, lane_stamp(meta->done, meta->queued));
        const bool was_revoked = script_lease_worker_revoked(&s_lease_pool, lease);
        script_lease_worker_finish(&s_lease_pool, lease);
        if (was_revoked) {
            static atomic_uint s_retired_log_count;
            const unsigned count = atomic_fetch_add(&s_retired_log_count, 1) + 1;
            const unsigned released = atomic_load(&meta->released);
            if (count <= 4 || (count & 15U) == 0 || released >= 250000U) {
                ESP_LOGW(TAG, "script-lease-retired lane=%u seq=%" PRIu32 " entry=%" PRIu32
                         " count=%u claim=%u enter=%u return=%u release=%u core=%u/%u cpu-valid=%u cpu-us=%" PRIu64,
                         idx, slot->scope.sequence, slot->scope.entry, count,
                         atomic_load(&meta->claimed), atomic_load(&meta->entered),
                         atomic_load(&meta->returned), released,
                         meta->start_core, meta->end_core,
                         slot->timing.has_cpu, slot->timing.cpu_us);
                if (meta->switches.count || meta->switches.overflow)
                    log_worker_switches(slot->scope.sequence, slot->scope.entry, &meta->switches);
            }
        }
    }
}

static esp_err_t init_script_lease_workers(void)
{
    script_lease_init(&s_lease_pool, s_lease_slots);
    /* Lane 0 stays on Core 1 (below media prio 5-8); Lane 1 runs on Core 0
     * (below LVGL prio 6 and Wi-Fi/LwIP) so a Core 1 media burst cannot stall
     * both lanes simultaneously while keeping all audio/UI priorities intact. */
    static const char *const names[SCRIPT_LEASE_SLOTS] = { "script_lane0", "script_lane1" };
    static const BaseType_t cores[SCRIPT_LEASE_SLOTS] = { 1, 0 };
    for (unsigned i = 0; i < SCRIPT_LEASE_SLOTS; ++i) {
        if (!s_lease_tasks[i] &&
            xTaskCreatePinnedToCoreWithCaps(
                script_lease_worker, names[i], SCRIPT_STACK_BYTES,
                (void *)(uintptr_t)i, tskIDLE_PRIORITY + 1, &s_lease_tasks[i],
                cores[i], MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
            return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool starter_script_paused_degraded(void)
{
    return s_script_degraded_paused && s_has_frame;
}

#endif
