#include "xiaotai_scene2d.h"
#include "xiaotai_script_scene.h"
#include "xiaotai_script_engine.h"
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t s_now_us = 1000000ULL;
static uint64_t mock_clock(void *u) { (void)u; return s_now_us; }
static uint64_t mock_cpu(void *u) { (void)u; return 1800ULL; }

static void test_car_game_reuse(const char *car_lua_path)
{
    enum { TAG_PLAYER = 1, TAG_OBSTACLE = 2, SPR_CAR = 0, SPR_OBS = 1 };
    scene2d_runtime_t rt;
    scene2d_init(&rt, 200, 200); /* 5 Hz Lua tick */

    /* Register car & obstacle sprites and scrolling road background. */
    assert(scene2d_register_sprite(&rt, SPR_CAR, &(scene2d_sprite_t){
        .part_count = 2,
        .parts = {
            {-10, -14, 20, 28, 0x38bdf8, true},
            {-8, -8, 16, 8, 0xe0f2fe, false},
        },
        .anim_dy = {0, 1, 0, -1},
    }));
    assert(scene2d_register_sprite(&rt, SPR_OBS, &(scene2d_sprite_t){
        .part_count = 1,
        .parts = {{-12, -10, 24, 20, 0xef4444, true}},
    }));
    assert(scene2d_set_bg_layer(&rt, 0, &(scene2d_bg_layer_t){
        .active = true, .x = 40, .y = 0, .w = 224, .h = 192,
        .color = 0x1e293b, .stripe_color = 0xfacc15,
        .stripe_w = 6, .stripe_h = 20, .stripe_spacing = 40,
        .scroll_vy_q8 = 120 * 256,
    }));
    assert(scene2d_register_hook(&rt, &(scene2d_feedback_hook_t){
        .kind = SCENE2D_HOOK_STEER_TAG, .target_tag = TAG_PLAYER, .param_vx_q8 = 240 * 256,
    }));
    scene2d_watch_overlap(&rt, TAG_PLAYER, TAG_OBSTACLE);
    assert(scene2d_set_timer(&rt, 0, 77, 100));

    /* Load real Lua 5.4 car_demo.lua (sandboxed core, zero stdlib required) */
    lua_State *L = luaL_newstate();
    assert(L);
    assert(luaL_dofile(L, car_lua_path) == LUA_OK);

    /* Initial versioned snapshot (v1) */
    scene2d_snapshot_t snap = {.version = SCENE2D_VERSION, .seq = 1, .timestamp_ms = 0, .entity_count = 2, .hud_count = 1};
    snap.entities[0] = (scene2d_entity_t){
        .id = 1, .tag = TAG_PLAYER, .layer = 2, .sprite_id = SPR_CAR, .visible = true,
        .x_q8 = 152 << 8, .y_q8 = 150 << 8, .scale_q8 = 256, .w = 20, .h = 28,
        .anim_speed_q8 = 8 * 256, .motion = SCENE2D_MOTION_STATIC,
        .bounds_mode = SCENE2D_BOUNDS_CLAMP, .min_x = 56, .min_y = 20, .max_x = 248, .max_y = 172,
    };
    snap.entities[1] = (scene2d_entity_t){
        .id = 2, .tag = TAG_OBSTACLE, .layer = 1, .sprite_id = SPR_OBS, .visible = true,
        .x_q8 = 152 << 8, .y_q8 = 20 << 8, .vy_q8 = 100 * 256, .scale_q8 = 256, .w = 24, .h = 20,
        .motion = SCENE2D_MOTION_LINEAR,
        .bounds_mode = SCENE2D_BOUNDS_WRAP, .min_x = 56, .min_y = 10, .max_x = 248, .max_y = 188,
    };
    snap.hud[0] = (scene2d_hud_text_t){.active = true, .x = 8, .y = 6, .color = 0xffffff, .text = "SCR:0 HIT:0"};
    assert(scene2d_apply_snapshot(&rt, &snap));

    /* Verify bad snapshot version rejected */
    scene2d_snapshot_t bad = snap;
    bad.version = 99;
    assert(!scene2d_apply_snapshot(&rt, &bad));

    /* Simulate 60 host frames (2 seconds at 30 FPS) with Lua running only at 5 Hz (every 6th frame). */
    bool steered_in_one_frame = false;
    int total_hits = 0;
    unsigned timer_events = 0;
    lua_app_frame_t frame = {0};
    for (unsigned f = 1; f <= 60; ++f) {
        const uint32_t now_ms = f * 33U;
        if (f == 10) {
            /* Player taps x=96 between Lua ticks -> immediate 1-frame steering response! */
            const int32_t before_x = rt.entities[0].x_q8 >> 8;
            scene2d_on_touch(&rt, 96, 150, now_ms);
            scene2d_step_host(&rt, 33);
            const int32_t after_x = rt.entities[0].x_q8 >> 8;
            assert(after_x < before_x); /* steered left on the VERY FIRST host frame! */
            steered_in_one_frame = true;
        } else {
            scene2d_step_host(&rt, 33);
        }
        assert(scene2d_render_frame(&rt, &frame));
        assert(frame.count >= 4 && frame.text_count == 1);

        if (f == 25) {
            /* Steer back to x=152 to collide with obstacle coming down center lane */
            scene2d_on_touch(&rt, 152, 150, now_ms);
        }

        if (f % 6 == 0) {
            /* Low-frequency 5 Hz Lua tick consumes queued host events */
            lua_getglobal(L, "step");
            lua_pushinteger(L, now_ms);
            lua_newtable(L);
            int idx = 1;
            scene2d_event_t ev;
            while (scene2d_pop_event(&rt, &ev)) {
                if (ev.kind == SCENE2D_EV_TIMER) ++timer_events;
                lua_newtable(L);
                const char *kname = ev.kind == SCENE2D_EV_TOUCH ? "touch"
                    : ev.kind == SCENE2D_EV_OVERLAP ? "overlap"
                    : ev.kind == SCENE2D_EV_OUT_OF_BOUNDS ? "oob"
                    : ev.kind == SCENE2D_EV_REACHED_TARGET ? "target" : "timer";
                lua_pushstring(L, kname); lua_setfield(L, -2, "kind");
                lua_pushinteger(L, ev.entity_a); lua_setfield(L, -2, "entity");
                lua_pushinteger(L, ev.x); lua_setfield(L, -2, "x");
                lua_pushinteger(L, ev.y); lua_setfield(L, -2, "y");
                lua_rawseti(L, -2, idx++);
            }
            assert(lua_pcall(L, 2, 1, 0) == LUA_OK);
            lua_getfield(L, -1, "hud");
            const char *hud = lua_tostring(L, -1);
            strncpy(snap.hud[0].text, hud, sizeof(snap.hud[0].text) - 1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "hits");
            total_hits = (int)lua_tointeger(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "obs_x");
            int32_t ox = (int32_t)lua_tointeger(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "obs_y");
            int32_t oy = (int32_t)lua_tointeger(L, -1);
            lua_pop(L, 2);

            snap.seq = f;
            snap.timestamp_ms = now_ms;
            snap.entities[0] = rt.entities[0]; /* preserve steered car transform */
            snap.entities[1] = rt.entities[1];
            if (oy == 16) { snap.entities[1].x_q8 = ox << 8; snap.entities[1].y_q8 = oy << 8; }
            assert(scene2d_apply_snapshot(&rt, &snap));
        }
    }
    assert(steered_in_one_frame && total_hits >= 1 && timer_events >= 10);
    lua_close(L);
    printf("car_demo Lua 5Hz + C 30FPS host: 1-frame steer=ok hits=%d timers=%u hud=\"%s\"\n",
           total_hits, timer_events, snap.hud[0].text);
}

static void test_aquarium_hybrid_and_exactly_once(const char *business_luac, const char *scene_luac)
{
    /* Load real bundled rev.6 aquarium business + SCN1 scene asset */
    static char bbytes[8192], sbytes[16384];
    FILE *fb = fopen(business_luac, "rb"), *fs = fopen(scene_luac, "rb");
    assert(fb && fs);
    size_t blen = fread(bbytes, 1, sizeof(bbytes), fb);
    size_t slen = fread(sbytes, 1, sizeof(sbytes), fs);
    assert(blen > 0 && slen > 0 && !fclose(fb) && !fclose(fs));

    lua_app_package_t pkg = {
        .source = bbytes, .length = blen, .builtin_bytecode = true,
        .engine = SCRIPT_HOST_LUA, .rtc = true, .permissions = SCRIPT_HOST_RTC,
    };
    script_engine_t eng = {.checkpoint_role = LUA_APP_CHECKPOINT_BUSINESS, .probe_cpu = mock_cpu};
    assert(script_engine_open(&eng, &pkg, mock_clock, NULL, NULL, NULL) == LUA_APP_OK);

    scene_plan_t plan = {0};
    assert(script_scene_load(&plan, eng.lua.vm, sbytes, slen) == LUA_APP_OK);

    /* Non-empty rev.6 save compatibility: {4, 123, 0, 0} */
    int32_t saved[LUA_APP_SAVE_WORDS] = {4, 123, 0, 0};
    lua_app_checkpoint_t committed = {.version = LUA_APP_CHECKPOINT_VERSION};
    lua_app_checkpoint_t proposal = {0};
    lua_app_frame_t effects = {0}, rendered = {0};
    script_frame_timing_t timing = {0};
    lua_app_input_t in = {.x = -1, .y = -1, .remote = -1, .lifecycle = SCRIPT_START, .authorized = true};
    assert(script_engine_checkpoint_step(&eng, &in, saved, &committed, &proposal, &effects,
                                         s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_OK);
    assert(effects.state[0] == 4 && effects.state[1] >= 123); /* non-empty save cold-read intact */
    committed = proposal;
    memcpy(saved, effects.state, sizeof(saved));

    /* Initialize generic scene2d runtime with data-driven word bindings */
    scene2d_runtime_t rt;
    scene2d_init(&rt, SCENE2D_IDLE_TICK_MS, SCENE2D_BUSY_TICK_MS);
    scene2d_bind_word_track(&rt, 0, 1, 2, 3, 38, 14, 266, 154);
    scene2d_bind_word_track(&rt, 1, 37, 38, 39, 38, 14, 266, 154);
    scene2d_bind_word_clock(&rt, 4, 8, 10, 450U);
    scene2d_register_hook(&rt, &(scene2d_feedback_hook_t){.kind = SCENE2D_HOOK_SPAWN_AT_TOUCH, .ttl_ms = 450U});
    scene2d_commit_words(&rt, &committed, 0);

    /* Simulate late Lua tick (300 ms delay): C host keeps animating 10 frames smoothly with zero Lua calls */
    lua_app_checkpoint_t prev_interp = {0}, interp = {0};
    unsigned moving_frames = 0;
    for (unsigned f = 1; f <= 10; ++f) {
        const uint32_t now_ms = f * 33U;
        if (f == 3) {
            /* Touch during late Lua tick -> immediate local pellet feedback on same frame! */
            scene2d_on_touch(&rt, 120, 60, now_ms);
        }
        scene2d_synthesize_words(&rt, now_ms, &interp);
        if (f == 3) assert(interp.words[8] != 0); /* optimistic pellet visible immediately (<33 ms) */
        assert(script_scene_render(&plan, &interp, &in, &rendered));
        assert(rendered.count > 10);
        if (f > 1 && interp.words[4] != prev_interp.words[4]) ++moving_frames;
        prev_interp = interp;
    }
    assert(moving_frames == 9);

    /* Exactly-once ledger settlement for feed + RTC ticket across a late/discarded tick */
    script_checkpoint_pending_t ledger = {0};
    const script_frame_scope_t sc_late = {10, 1, 6, 1}, sc_ok = {11, 1, 6, 1};
    lua_app_input_t feed_mic = {.x = 120, .y = 60, .remote = -1, .lifecycle = SCRIPT_RESUME,
                                .authorized = true, .intent = LUA_APP_UNMUTE, .consent = 7, .session = 7, .phase = 4, .ms = 350};
    assert(script_checkpoint_offer(&ledger, sc_late, &feed_mic, s_now_us + SCRIPT_PUBLISH_US));
    /* Late tick arrives past 146 ms -> discarded uncommitted, input NOT lost */
    assert(script_checkpoint_discard_unsent(&ledger, sc_late));
    assert(ledger.phase == SCRIPT_CHECKPOINT_EMPTY);

    /* Next Lua tick commits feed + unmute exactly once */
    s_now_us += 200000ULL;
    assert(script_checkpoint_offer(&ledger, sc_ok, &feed_mic, s_now_us + SCRIPT_PUBLISH_US));
    assert(script_engine_checkpoint_step(&eng, &feed_mic, saved, &committed, &proposal, &effects,
                                         s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_OK);
    assert(script_checkpoint_commit(&ledger, sc_ok, sc_ok, s_now_us + 4000ULL,
                                    &proposal, &committed, &effects));
    /* Duplicate commit of same scope rejected */
    assert(!script_checkpoint_commit(&ledger, sc_ok, sc_ok, s_now_us + 5000ULL,
                                     &proposal, &committed, &effects));
    scene2d_commit_words(&rt, &committed, 350);
    assert(!rt.feedback_point_active); /* optimistic pellet reconciled with Lua snapshot */
    assert(effects.request.action == LUA_APP_UNMUTE && effects.request.handle == 7 && effects.request.ticket);
    assert(script_checkpoint_receipt(&ledger, sc_ok, SCRIPT_CHECKPOINT_RTC, effects.request.ticket, true));
    assert(!script_checkpoint_receipt(&ledger, sc_ok, SCRIPT_CHECKPOINT_RTC, effects.request.ticket, true));
    assert(script_checkpoint_retire(&ledger, s_now_us + 6000ULL));

    script_engine_close(&eng);
    printf("aquarium rev.6 hybrid: save=%d/%d moving_during_late=%u immediate_pellet=ok exactly_once_unmute=ok\n",
           effects.state[0], effects.state[1], moving_frames);
}

static uint64_t s_wedge_clock_us = 1000000ULL;
static unsigned s_wedge_clock_calls = 0;
static uint64_t wedge_clock_us(void *ctx)
{
    (void)ctx;
    /* Jump past deadline inside the Lua hook (after VM entry) so the VM
     * aborts mid-call and closes engine->lua.vm (reproducing the Step 4 wedge). */
    ++s_wedge_clock_calls;
    if (s_wedge_clock_calls >= 4) s_wedge_clock_us += 200000ULL;
    return s_wedge_clock_us;
}

static void test_vm_closed_reopen_recovery(const char *business_luac, const char *scene_luac)
{
    static char bbytes[8192], sbytes[16384];
    FILE *fb = fopen(business_luac, "rb"), *fs = fopen(scene_luac, "rb");
    assert(fb && fs);
    size_t blen = fread(bbytes, 1, sizeof(bbytes), fb);
    size_t slen = fread(sbytes, 1, sizeof(sbytes), fs);
    assert(blen > 0 && slen > 0 && !fclose(fb) && !fclose(fs));

    lua_app_package_t pkg = {
        .source = bbytes, .length = blen, .builtin_bytecode = true,
        .engine = SCRIPT_HOST_LUA, .rtc = true, .permissions = SCRIPT_HOST_RTC,
    };
    script_engine_t eng = {
        .checkpoint_role = LUA_APP_CHECKPOINT_BUSINESS,
        .checkpoint_retain_clean_vm = true,
        .probe_cpu = mock_cpu,
        .deadline_us = s_now_us + 500000ULL,
    };
    assert(script_engine_open(&eng, &pkg, mock_clock, NULL, NULL, NULL) == LUA_APP_OK);

    scene_plan_t plan = {0};
    assert(script_scene_load(&plan, eng.lua.vm, sbytes, slen) == LUA_APP_OK);

    int32_t saved[LUA_APP_SAVE_WORDS] = {5, 19807, 0, 0};
    lua_app_checkpoint_t committed = {.version = LUA_APP_CHECKPOINT_VERSION};
    lua_app_checkpoint_t proposal = {0};
    lua_app_frame_t effects = {0}, rendered = {0};
    script_frame_timing_t timing = {0};
    lua_app_input_t start_in = {.x = -1, .y = -1, .remote = -1, .lifecycle = SCRIPT_START, .authorized = true};
    assert(script_engine_checkpoint_step(&eng, &start_in, saved, &committed, &proposal, &effects,
                                         s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_OK);
    committed = proposal;
    memcpy(saved, effects.state, sizeof(saved));

    scene2d_runtime_t rt;
    scene2d_init(&rt, SCENE2D_IDLE_TICK_MS, SCENE2D_BUSY_TICK_MS);
    scene2d_bind_word_track(&rt, 0, 1, 2, 3, 38, 14, 266, 154);
    scene2d_bind_word_clock(&rt, 4, 8, 10, 450U);
    scene2d_commit_words(&rt, &committed, 0);
    assert(rt.lua_commits == 1);

    /* Force mid-call hook deadline expiry during active call -> closes eng.lua.vm */
    s_wedge_clock_us = s_now_us;
    s_wedge_clock_calls = 0;
    eng.clock = wedge_clock_us;
    eng.lua.clock = wedge_clock_us;
    lua_app_input_t call_in = {.x = -1, .y = -1, .remote = -1, .lifecycle = SCRIPT_RESUME,
                               .authorized = true, .phase = 4, .session = 2, .ms = 200};
    lua_app_result_t exp = script_engine_checkpoint_step(&eng, &call_in, saved, &committed, &proposal,
                                                         &effects, s_wedge_clock_us + SCRIPT_PUBLISH_US, &timing);
    assert(exp == LUA_APP_EXPIRED);
    assert(eng.lua.vm == NULL); /* Exact root cause of Step 4 permanent wedge */

    /* Without reopen, subsequent steps fail forever with LUA_APP_INVALID */
    eng.clock = mock_clock;
    eng.lua.clock = mock_clock;
    assert(script_engine_checkpoint_step(&eng, &call_in, saved, &committed, &proposal, &effects,
                                         s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_INVALID);

    /* Host continues smooth rendering while VM is closed */
    lua_app_checkpoint_t interp = {0};
    scene2d_synthesize_words(&rt, 250, &interp);
    assert(script_scene_render(&plan, &interp, &call_in, &rendered));

    /* Hybrid recovery reopens business VM with normal load budget (checkpoint_reopen_cpu_us = 0) */
    script_engine_close(&eng);
    eng.checkpoint_role = LUA_APP_CHECKPOINT_BUSINESS;
    eng.checkpoint_reopen_cpu_us = 0;
    eng.probe_cpu = mock_cpu;
    eng.deadline_us = s_now_us + SCRIPT_PUBLISH_US;
    assert(script_engine_open(&eng, &pkg, mock_clock, NULL, NULL, NULL) == LUA_APP_OK);
    assert(eng.lua.vm != NULL);

    /* Next Lua tick immediately resumes commits and settles pending LUA_APP_UNMUTE */
    script_checkpoint_pending_t ledger = {0};
    const script_frame_scope_t sc = {20, 2, 6, 2};
    lua_app_input_t unmute_in = {.x = -1, .y = -1, .remote = -1, .lifecycle = SCRIPT_RESUME,
                                 .authorized = true, .intent = LUA_APP_UNMUTE, .consent = 9,
                                 .session = 9, .phase = 4, .ms = 400};
    assert(script_checkpoint_offer(&ledger, sc, &unmute_in, s_now_us + SCRIPT_PUBLISH_US));
    assert(script_engine_checkpoint_step(&eng, &unmute_in, saved, &committed, &proposal, &effects,
                                         s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_OK);
    assert(script_checkpoint_commit(&ledger, sc, sc, s_now_us + 3000ULL, &proposal, &committed, &effects));
    scene2d_commit_words(&rt, &committed, 400);
    assert(rt.lua_commits == 2);
    assert(effects.request.action == LUA_APP_UNMUTE && effects.request.handle == 9 && effects.request.ticket);
    assert(effects.state[0] == 5 && effects.state[1] >= 19807);

    script_engine_close(&eng);
    printf("vm-closed reopen recovery: expired->closed->reopen->unmute_commit=ok lua_commits=%u\n",
           rt.lua_commits);
}

static uint64_t s_jitter_cpu_us = 0;
static uint64_t jitter_cpu_us(void *ctx)
{
    (void)ctx;
    s_jitter_cpu_us += 2200ULL; /* Accumulates ~6.6 ms CPU over 3 reads (> 6 ms, < 15 ms) */
    return s_jitter_cpu_us;
}

static void test_smooth_blend_and_async_budget(const char *business_luac)
{
    /* 1) Verify smooth reconciliation: zero backward snap when a new Lua
     *    snapshot arrives behind the extrapolated host display position. */
    scene2d_runtime_t rt;
    scene2d_init(&rt, SCENE2D_IDLE_TICK_MS, SCENE2D_BUSY_TICK_MS);
    scene2d_bind_word_track(&rt, 0, 1, 2, 3, 38, 14, 266, 154);
    scene2d_bind_word_clock(&rt, 4, 8, 10, 450U);

    lua_app_checkpoint_t s0 = {.version = LUA_APP_CHECKPOINT_VERSION};
    s0.words[1] = 100; s0.words[2] = 80; s0.words[3] = 1;
    scene2d_commit_words(&rt, &s0, 0);

    lua_app_checkpoint_t s1 = s0;
    s1.words[1] = 110; /* +10 px in 200 ms -> vx = +50 px/s */
    scene2d_commit_words(&rt, &s1, 200);

    /* At t=400 ms, host extrapolates forward to ~120 px */
    lua_app_checkpoint_t before_snap = {0};
    scene2d_synthesize_words(&rt, 400, &before_snap);
    assert(before_snap.words[1] >= 118);

    /* New Lua snapshot arrives at t=400 ms with x=114 (6 px behind display!) */
    lua_app_checkpoint_t s2 = s1;
    s2.words[1] = 114;
    scene2d_commit_words(&rt, &s2, 400);

    /* Immediately after commit (t=400 ms), host must NOT snap backwards to 114 */
    lua_app_checkpoint_t after_snap = {0};
    scene2d_synthesize_words(&rt, 400, &after_snap);
    assert(after_snap.words[1] >= before_snap.words[1] - 1);

    /* 2) Verify Plan B async logic-lane budget absorbs 6.6 ms CPU jitter and
     *    250 ms audio preemption without closing/reopening the Lua VM. */
    static char bbytes[8192];
    FILE *fb = fopen(business_luac, "rb");
    assert(fb);
    size_t blen = fread(bbytes, 1, sizeof(bbytes), fb);
    assert(blen > 0 && !fclose(fb));

    lua_app_package_t pkg = {
        .source = bbytes, .length = blen, .builtin_bytecode = true,
        .engine = SCRIPT_HOST_LUA, .rtc = true, .permissions = SCRIPT_HOST_RTC,
    };
    script_engine_t eng = {
        .checkpoint_role = LUA_APP_CHECKPOINT_BUSINESS,
        .checkpoint_retain_clean_vm = true,
        .async_cpu_us = SCENE2D_LUA_CPU_US,
        .probe_cpu = mock_cpu,
        .deadline_us = s_now_us + SCENE2D_LUA_WALL_US,
    };
    assert(script_engine_open(&eng, &pkg, mock_clock, NULL, NULL, NULL) == LUA_APP_OK);

    int32_t saved[LUA_APP_SAVE_WORDS] = {6, 20112, 0, 0};
    lua_app_checkpoint_t committed = {.version = LUA_APP_CHECKPOINT_VERSION};
    lua_app_checkpoint_t proposal = {0};
    lua_app_frame_t effects = {0};
    script_frame_timing_t timing = {0};
    lua_app_input_t start_in = {.x = -1, .y = -1, .remote = -1, .lifecycle = SCRIPT_START, .authorized = true};
    assert(script_engine_checkpoint_step(&eng, &start_in, saved, &committed, &proposal, &effects,
                                         s_now_us + SCENE2D_LUA_WALL_US, &timing) == LUA_APP_OK);
    committed = proposal;

    /* Simulate 6.6 ms CPU jitter under PSRAM contention + 250 ms audio preemption */
    s_jitter_cpu_us = 0;
    eng.probe_cpu = jitter_cpu_us;
    s_wedge_clock_us = s_now_us;
    s_wedge_clock_calls = 0;
    eng.clock = wedge_clock_us;
    eng.lua.clock = wedge_clock_us;
    lua_app_input_t call_in = {.x = -1, .y = -1, .remote = -1, .lifecycle = SCRIPT_RESUME,
                               .authorized = true, .phase = 4, .session = 2, .ms = 400};
    lua_app_result_t r = script_engine_checkpoint_step(&eng, &call_in, saved, &committed, &proposal,
                                                       &effects, s_wedge_clock_us + SCENE2D_LUA_WALL_US, &timing);
    assert(r == LUA_APP_OK);
    assert(eng.lua.vm != NULL); /* Zero VM close/reopen! */
    assert(timing.has_cpu && timing.cpu_us <= SCENE2D_LUA_CPU_US);

    script_engine_close(&eng);
    printf("smooth blend & async budget: before=%d after=%d async_cpu_us=%llu vm_kept=ok\n",
           before_snap.words[1], after_snap.words[1], (unsigned long long)timing.cpu_us);
}

static void test_dirty_rect_pixel_equivalence(const char *business_luac, const char *scene_luac)
{
    const int16_t W = LUA_APP_WIDTH, H = LUA_APP_HEIGHT;
    const size_t n_px = (size_t)W * (size_t)H;
    uint16_t *dirty_px = calloc(n_px, sizeof(uint16_t));
    uint16_t *bg_px = calloc(n_px, sizeof(uint16_t));
    uint16_t *ref_px = calloc(n_px, sizeof(uint16_t));
    assert(dirty_px && bg_px && ref_px);

    scene2d_fb_t fb_dirty, fb_ref;
    scene2d_fb_init(&fb_dirty, dirty_px, bg_px, W, H, true);
    scene2d_fb_init(&fb_ref, ref_px, NULL, W, H, true);

    /* Part 1: Synthetic multi-frame motion, overlap, spawn, despawn, and scrolling-BG fallback */
    lua_app_frame_t prev = {0}, curr = {0};
    bool has_prev = false;
    uint64_t steady_dirty_sum = 0;
    unsigned steady_frames = 0;
    for (unsigned f = 0; f < 24; ++f) {
        curr = (lua_app_frame_t){0};
        /* Static background layers (3 shapes); on f=20-21 shape 1 scrolls, on f=22-23 shape 0 changes */
        const int16_t scroll = (f >= 20) ? (int16_t)((f - 19) * 8) : 0;
        const uint32_t sky = (f >= 22) ? (0x103050U + (f - 21U) * 0x040404U) : 0x103050U;
        curr.scene[curr.count++] = (lua_app_shape_t){.x = 0, .y = 0, .w = W, .h = H, .color = sky};
        curr.scene[curr.count++] = (lua_app_shape_t){.x = scroll, .y = 180, .w = (int16_t)(W - scroll), .h = 60, .color = 0xC0A060};
        curr.scene[curr.count++] = (lua_app_shape_t){.x = 20, .y = 160, .w = 40, .h = 25, .color = 0x406050, .rounded = true};
        /* Dynamic entity A (moving right, rounded) */
        curr.scene[curr.count++] = (lua_app_shape_t){.x = (int16_t)(40 + f * 6), .y = 70, .w = 34, .h = 20, .color = 0xFF8822, .rounded = true};
        /* Dynamic entity B (moving left, overlapping A mid-sequence) */
        curr.scene[curr.count++] = (lua_app_shape_t){.x = (int16_t)(220 - f * 5), .y = 74, .w = 28, .h = 18, .color = 0x22CCFF, .rounded = true};
        /* Spawn entity C on frames 5..14, then despawn on frame 15 */
        if (f >= 5 && f <= 14) {
            curr.scene[curr.count++] = (lua_app_shape_t){.x = 150, .y = (int16_t)(30 + (f - 5) * 8), .w = 8, .h = 8, .color = 0xFFEE44, .rounded = true};
        }

        scene2d_dirty_list_t dirty = {0};
        scene2d_fb_render_dirty(&fb_dirty, has_prev ? &prev : NULL, &curr, &dirty);
        scene2d_fb_render_full(&fb_ref, &curr);
        assert(memcmp(dirty_px, ref_px, n_px * sizeof(uint16_t)) == 0);

        if (f >= 2 && f < 20) {
            assert(!dirty.full_redraw);
            assert(fb_dirty.bg_valid && fb_dirty.static_prefix == 3);
            steady_dirty_sum += dirty.dirty_pixels;
            ++steady_frames;
        }
        if (f == 20 || f >= 22) {
            /* Background change / scrolling fallback -> clean full redraw, bit-identical */
            assert(dirty.full_redraw);
        }
        prev = curr;
        has_prev = true;
    }
    const double synth_dirty_pct = 100.0 * (double)steady_dirty_sum / ((double)steady_frames * (double)n_px);
    assert(synth_dirty_pct < 10.0);

    /* Part 2: Real bundled rev.6 aquarium SCN1 frames */
    static char bbytes[8192], sbytes[16384];
    FILE *fb = fopen(business_luac, "rb"), *fs = fopen(scene_luac, "rb");
    assert(fb && fs);
    size_t blen = fread(bbytes, 1, sizeof(bbytes), fb);
    size_t slen = fread(sbytes, 1, sizeof(sbytes), fs);
    assert(blen > 0 && slen > 0 && !fclose(fb) && !fclose(fs));

    lua_app_package_t pkg = {
        .source = bbytes, .length = blen, .builtin_bytecode = true,
        .engine = SCRIPT_HOST_LUA, .rtc = true, .permissions = SCRIPT_HOST_RTC,
    };
    script_engine_t eng = {.checkpoint_role = LUA_APP_CHECKPOINT_BUSINESS, .probe_cpu = mock_cpu};
    assert(script_engine_open(&eng, &pkg, mock_clock, NULL, NULL, NULL) == LUA_APP_OK);
    scene_plan_t plan = {0};
    assert(script_scene_load(&plan, eng.lua.vm, sbytes, slen) == LUA_APP_OK);

    int32_t saved[LUA_APP_SAVE_WORDS] = {5, 20000, 0, 0};
    lua_app_checkpoint_t committed = {.version = LUA_APP_CHECKPOINT_VERSION};
    lua_app_checkpoint_t proposal = {0};
    lua_app_frame_t effects = {0};
    script_frame_timing_t timing = {0};
    lua_app_input_t in = {.x = -1, .y = -1, .remote = -1, .lifecycle = SCRIPT_START, .authorized = true};
    assert(script_engine_checkpoint_step(&eng, &in, saved, &committed, &proposal, &effects,
                                         s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_OK);
    committed = proposal;

    scene2d_runtime_t rt;
    scene2d_init(&rt, SCENE2D_IDLE_TICK_MS, SCENE2D_BUSY_TICK_MS);
    scene2d_bind_word_track(&rt, 0, 1, 2, 3, 38, 14, 266, 154);
    scene2d_bind_word_clock(&rt, 4, 8, 10, 450U);
    scene2d_commit_words(&rt, &committed, 0);

    scene2d_fb_invalidate(&fb_dirty);
    has_prev = false;
    uint64_t aq_dirty_sum = 0;
    unsigned aq_steady = 0;
    for (unsigned f = 0; f < 15; ++f) {
        lua_app_checkpoint_t interp = {0};
        scene2d_synthesize_words(&rt, f * 40U, &interp);
        curr = (lua_app_frame_t){0};
        assert(script_scene_render(&plan, &interp, &in, &curr));
        scene2d_dirty_list_t dirty = {0};
        scene2d_fb_render_dirty(&fb_dirty, has_prev ? &prev : NULL, &curr, &dirty);
        scene2d_fb_render_full(&fb_ref, &curr);
        assert(memcmp(dirty_px, ref_px, n_px * sizeof(uint16_t)) == 0);
        if (f >= 2) {
            aq_dirty_sum += dirty.dirty_pixels;
            ++aq_steady;
        }
        prev = curr;
        has_prev = true;
    }
    const double aq_dirty_pct = 100.0 * (double)aq_dirty_sum / ((double)aq_steady * (double)n_px);
    assert(aq_dirty_pct < 35.0);

    script_engine_close(&eng);
    free(dirty_px);
    free(bg_px);
    free(ref_px);
    printf("dirty-rect pixel-equivalence: bit_identical=ok synth_dirty=%.1f%% aq_dirty=%.1f%% prefix=%u\n",
           synth_dirty_pct, aq_dirty_pct, (unsigned)fb_dirty.static_prefix);
}

static void test_sprite_pack_blitter_and_equivalence(const char *pack_path)
{
    static uint8_t blob[16384];
    FILE *fp = fopen(pack_path, "rb");
    assert(fp);
    size_t len = fread(blob, 1, sizeof(blob), fp);
    assert(len > 0 && !fclose(fp));

    const int16_t W = 304, H = 192;
    const size_t n_px = (size_t)W * (size_t)H;
    uint16_t *dirty_px = calloc(n_px, sizeof(uint16_t));
    uint16_t *bg_px = calloc(n_px, sizeof(uint16_t));
    uint16_t *ref_px = calloc(n_px, sizeof(uint16_t));
    uint16_t *board2_px = calloc(n_px, sizeof(uint16_t));
    assert(dirty_px && bg_px && ref_px && board2_px);

    scene2d_pack_t pack;
    assert(scene2d_pack_load(&pack, blob, len, true));
    assert(pack.sprite_count == 12 && pack.variant_count == 4 && pack.dyn_rule_count == 12);

    scene2d_fb_t fb_dirty, fb_ref;
    scene2d_fb_init(&fb_dirty, dirty_px, bg_px, W, H, true);
    scene2d_fb_init(&fb_ref, ref_px, NULL, W, H, true);

    /* Board 21201 seed (0x6837b10d): Mint Neon fish (well-fed prog=45) + Visitor (young prog=5) */
    scene2d_pack_set_seed(&pack, 0x6837b10dU);
    lua_app_checkpoint_t words = {.version = LUA_APP_CHECKPOINT_VERSION};
    words.words[54] = 80; words.words[2] = 74; words.words[55] = 1; words.words[42] = 45;
    words.words[56] = 210; words.words[38] = 96; words.words[57] = -1; words.words[40] = 5;
    words.words[52] = 1; words.words[47] = 3;
    words.words[46] = 1; /* Visitor visible */
    words.words[8] = (140 & 511) | (60 << 9); /* Active pellet */

    uint64_t steady_dirty_sum = 0;
    unsigned steady_frames = 0;
    for (unsigned f = 0; f < 20; ++f) {
        const uint32_t now_ms = f * 40U;
        words.words[54] = (int32_t)(80 + f * 4);
        words.words[55] = (f < 10) ? 1 : -1; /* Test both normal & horizontal flip */
        words.words[56] = (int32_t)(210 - f * 3);
        scene2d_dirty_list_t dirty = {0};
        scene2d_fb_render_pack_dirty(&fb_dirty, &pack, &words, now_ms, &dirty);
        scene2d_fb_render_pack_full(&fb_ref, &pack, &words, now_ms);
        assert(memcmp(dirty_px, ref_px, n_px * sizeof(uint16_t)) == 0);
        if (f >= 1) {
            assert(!dirty.full_redraw);
            steady_dirty_sum += dirty.dirty_pixels;
            ++steady_frames;
        }
    }
    const double pack_dirty_pct = 100.0 * (double)steady_dirty_sum / ((double)steady_frames * (double)n_px);
    assert(pack_dirty_pct < 18.0);

    words.words[55] = 1;
    words.words[57] = -1;
    for (unsigned sample = 0; sample < 4; ++sample) {
        words.words[59] = sample == 0 ? 255 : 0;
        words.words[60] = sample == 1 || sample == 2 ? 240 : 0;
        if (sample == 2) words.words[56] = 0; /* A hidden fish cannot emit. */
        if (sample == 3) words.words[56] = 210;
        scene2d_fb_render_pack_dirty(&fb_dirty, &pack, &words, 900 + sample * 110, NULL);
        scene2d_fb_render_pack_full(&fb_ref, &pack, &words, 900 + sample * 110);
        assert(memcmp(dirty_px, ref_px, n_px * sizeof(uint16_t)) == 0);
        const scene2d_sprite_inst_t tip = pack.prev_sprites[pack.prev_sprite_count - 1];
        if (sample < 2) {
            assert(tip.sprite_id == 11 && tip.flip_x == (sample == 1));
            const int x = sample == 0 ? words.words[54] : words.words[56];
            assert(sample == 0 ? tip.x > x : tip.x < x);
        } else {
            assert(tip.sprite_id != 11);
        }
    }

    /* Board 31201 seed (0xcfa7fb8f): Coral Clownfish + Variant 3 -> must differ visually! */
    scene2d_fb_t fb_b2;
    scene2d_fb_init(&fb_b2, board2_px, NULL, W, H, true);
    scene2d_pack_set_seed(&pack, 0xcfa7fb8fU);
    scene2d_fb_render_pack_full(&fb_b2, &pack, &words, 0);
    assert(memcmp(dirty_px, board2_px, n_px * sizeof(uint16_t)) != 0);

    free(dirty_px);
    free(bg_px);
    free(ref_px);
    free(board2_px);
    printf("SPK1 cyber sprite pack: bytes=%zu bit_identical=ok dirty=%.1f%% dual_board_variety=ok\n",
           len, pack_dirty_pct);
}

static void test_default_visitor_fish_without_peer_telemetry(const char *business_path)
{
    char bsrc[8192];
    FILE *source = fopen(business_path, "rb");
    assert(source);
    size_t blen = fread(bsrc, 1, sizeof(bsrc), source);
    assert(blen && blen < sizeof(bsrc) && !fclose(source));
    lua_app_package_t package = {
        .source = bsrc, .length = blen, .builtin_bytecode = true,
        .engine = SCRIPT_HOST_LUA, .rtc = true, .permissions = SCRIPT_HOST_RTC,
    };
    script_engine_t eng = {.checkpoint_role = LUA_APP_CHECKPOINT_BUSINESS, .probe_cpu = mock_cpu};
    assert(script_engine_open(&eng, &package, mock_clock, NULL, NULL, NULL) == LUA_APP_OK);

    lua_app_checkpoint_t state = {.version = LUA_APP_CHECKPOINT_VERSION};
    lua_app_checkpoint_t next = {0};
    int32_t saved[LUA_APP_SAVE_WORDS] = {4, 100, 0, 0};
    lua_app_frame_t effects = {0};
    script_frame_timing_t timing = {0};
    lua_app_input_t in = {
        .phase = 0, .online = false, .guest = false, .generation = 0,
        .ms = 100, .x = -1, .y = -1, .remote = -1, .authorized = true, .lifecycle = SCRIPT_START,
    };
    /* 1. Idle (no call): only 1 fish (visitor word 37 == 0). */
    assert(script_engine_checkpoint_step(&eng, &in, saved, &state, &next, &effects,
                                         s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_OK);
    state = next;
    assert(state.words[1] > 0 && state.words[37] == 0);

    /* 2. Active audio call with ZERO peer telemetry (old FW or peer outside aquarium):
     * visitor fish (words 37..39) must appear and swim automatically with visible bit set! */
    in.lifecycle = SCRIPT_RESUME;
    in.phase = 4; /* AQUARIUM_ACTIVE */
    in.online = true;
    in.guest = false;
    in.standard_call_role = 2;
    in.generation = 77;
    in.session = 77;
    in.has_remote = false;
    in.ms = 500;
    assert(script_engine_checkpoint_step(&eng, &in, saved, &state, &next, &effects,
                                         s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_OK);
    state = next;
    const int32_t vx1 = state.words[37];
    const int32_t vy1 = state.words[38];
    assert(vx1 >= 38 && vx1 <= 266 && vy1 >= 14 && vy1 <= 154);
    assert((state.words[46] & 1) != 0); /* visible bit set -> 2 fish total */

    in.ms = 1500;
    assert(script_engine_checkpoint_step(&eng, &in, saved, &state, &next, &effects,
                                         s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_OK);
    state = next;
    assert(state.words[37] != vx1); /* default visitor fish is swimming */

    /* 3. If peer later sends real XAM1 fish telemetry (kind=0), live coords take over. */
    in.ms = 1700;
    in.has_remote = true;
    /* kind=0, seq=1, x/2=100 (200), y/2=40 (80), dir=1, prog/4=5 (20) */
    in.remote = (int32_t)(0x40000000U | (1U << 20) | (5U << 16) | (1U << 15) | (40U << 8) | 100U);
    assert(script_engine_checkpoint_step(&eng, &in, saved, &state, &next, &effects,
                                         s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_OK);
    state = next;
    assert(state.words[37] == 200 && state.words[38] == 80 && state.words[39] == 1 && state.words[40] == 20);

    /* 4. Call ends -> cleanly returns to 1 fish (words[37] == 0). */
    in.ms = 2000;
    in.phase = 0;
    in.online = false;
    in.generation = 0;
    in.session = 0;
    in.has_remote = false;
    assert(script_engine_checkpoint_step(&eng, &in, saved, &state, &next, &effects,
                                         s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_OK);
    state = next;
    assert(state.words[37] == 0);

    script_engine_close(&eng);
    puts("default visitor fish without peer telemetry: idle=1fish solo_call=2fish_swimming live_upgrade=ok hangup=1fish");
}

typedef struct {
    script_engine_t engine;
    lua_app_checkpoint_t words;
    lua_app_input_t input;
    int32_t saved[LUA_APP_SAVE_WORDS];
} test_tank_t;

static int32_t tank_step(test_tank_t *tank, int32_t ms, int32_t incoming)
{
    lua_app_checkpoint_t next;
    lua_app_frame_t effects = {0};
    script_frame_timing_t timing = {0};
    tank->input.ms = ms;
    tank->input.has_remote = incoming != -1;
    tank->input.remote = incoming;
    assert(script_engine_checkpoint_step(&tank->engine, &tank->input, tank->saved, &tank->words,
                                         &next, &effects, s_now_us + SCRIPT_PUBLISH_US, &timing) == LUA_APP_OK);
    tank->words = next;
    tank->input.lifecycle = SCRIPT_RESUME;
    return effects.send ? effects.message : -1;
}

static void test_standard_visit_appearance(const char *business_path, const char *pack_path,
                                           const char *package_path)
{
    char source[8192];
    FILE *file = fopen(business_path, "rb");
    assert(file);
    const size_t length = fread(source, 1, sizeof(source), file);
    assert(length && length < sizeof(source) && !fclose(file));
    const lua_app_package_t package = {
        .source = source, .length = length, .builtin_bytecode = true,
        .engine = SCRIPT_HOST_LUA, .rtc = true, .permissions = SCRIPT_HOST_RTC,
    };
    static char bundle[LUA_APP_COMPILED_MAX];
    file = fopen(package_path, "rb");
    assert(file);
    const size_t bundle_bytes = fread(bundle, 1, sizeof(bundle), file);
    assert(bundle_bytes && bundle_bytes < sizeof(bundle) && !fclose(file));
    lua_app_package_t bundled = package;
    bundled.source = bundle;
    bundled.length = bundle_bytes;
    enum { W = 304, H = 192 };
    static uint8_t blob[16384];
    static uint16_t pixels[2][W * H], backgrounds[2][W * H];
    file = fopen(pack_path, "rb");
    assert(file);
    const size_t bytes = fread(blob, 1, sizeof(blob), file);
    assert(bytes && !fclose(file));
    const uint32_t seeds[2] = {0x6837b10dU, 0xcfa7fb8fU};
    const int32_t sizes[2] = {27, 53};
    for (unsigned visit = 0; visit < 3; ++visit) {
        const unsigned guest = visit % 2, owner = guest ^ 1U;
        test_tank_t tanks[2] = {0};
        scene2d_pack_t packs[2];
        scene2d_fb_t framebuffers[2];
        int32_t appearance[2];
        for (unsigned board = 0; board < 2; ++board) {
            test_tank_t *tank = &tanks[board];
            tank->engine.checkpoint_role = LUA_APP_CHECKPOINT_BUSINESS;
            tank->engine.probe_cpu = mock_cpu;
            tank->words.version = LUA_APP_CHECKPOINT_VERSION;
            tank->saved[0] = sizes[board];
            tank->input = (lua_app_input_t){
                .scene_seed = seeds[board] + (visit == 2 && board == 0 ? 5U : 0U),
                .phase = 0, .authorized = true, .x = -1, .y = -1, .lifecycle = SCRIPT_START,
            };
            const lua_app_result_t opened = script_engine_open(&tank->engine, board ? &bundled : &package,
                                                               mock_clock, NULL, NULL, NULL);
            if (opened != LUA_APP_OK) fprintf(stderr, "tank %u: %s\n", board, lua_app_result_name(opened));
            assert(opened == LUA_APP_OK);
            assert(scene2d_pack_load(&packs[board], blob, bytes, true));
            scene2d_pack_set_seed(&packs[board], (uint32_t)tank->input.scene_seed);
            scene2d_fb_init(&framebuffers[board], pixels[board], backgrounds[board], W, H, true);
            assert(tank_step(tank, 10, -1) == -1);
            assert(tank->words.words[53] == 0 && tank->words.words[56] == 0);
            tank->input.can_send = tank->input.online = true;
            tank->input.phase = 4;
            tank->input.generation = tank->input.session = 1;
            tank->input.standard_call_role = board == guest ? 2 : 1;
            appearance[board] = tank_step(tank, 200, -1);
            assert((appearance[board] & 0xfe000000U) == 0x20000000U);
        }
        int32_t previous = 0;
        for (int32_t ms = 300; ms <= 1700; ms += 100) {
            for (unsigned board = 0; board < 2; ++board) {
                test_tank_t *tank = &tanks[board];
                (void)tank_step(tank, ms, appearance[board ^ 1U]); /* Duplicate cannot replay arrival. */
                scene2d_fb_render_pack_dirty(&framebuffers[board], &packs[board], &tank->words, ms, NULL);
            }
            const lua_app_checkpoint_t *visiting = &tanks[guest].words;
            const lua_app_checkpoint_t *receiving = &tanks[owner].words;
            if (ms < 950) {
                assert(visiting->words[53] == 0 && visiting->words[54] > previous);
                assert(receiving->words[56] == 360);
                previous = visiting->words[54];
            } else {
                assert(visiting->words[53] == (int32_t)(((uint32_t)tanks[owner].input.scene_seed & 1023U) + 1U));
                assert(memcmp(backgrounds[guest], backgrounds[owner], sizeof(backgrounds[owner])) == 0);
                if (ms > 1000 && ms < 1500) {
                    assert(visiting->words[54] < 360 && visiting->words[54] > visiting->words[1]);
                    assert(receiving->words[56] < 360 && receiving->words[56] > receiving->words[37]);
                }
            }
        }
        for (unsigned board = 0; board < 2; ++board) {
            scene2d_pack_t *pack = &packs[board], *peer = &packs[board ^ 1U];
            assert(pack->prev_sprite_count >= 2 && peer->prev_sprite_count >= 2);
            const scene2d_sprite_inst_t local = pack->prev_sprites[pack->prev_sprite_count - 2];
            const scene2d_sprite_inst_t remote = peer->prev_sprites[peer->prev_sprite_count - 1];
            assert(local.sprite_id == remote.sprite_id && local.scale == remote.scale);
            assert(memcmp(pack->sprites[local.sprite_id].palette,
                          peer->sprites[remote.sprite_id].palette,
                          sizeof(pack->sprites[local.sprite_id].palette)) == 0);
            assert(tanks[board].words.words[40] == sizes[board ^ 1U]);
        }
        if (visit == 2) assert(tanks[0].words.words[52] == tanks[1].words.words[52]);
        for (unsigned board = 0; board < 2; ++board) {
            test_tank_t *tank = &tanks[board];
            tank->input.online = tank->input.can_send = false;
            tank->input.generation = tank->input.session = tank->input.standard_call_role = 0;
            assert(tank_step(tank, 1900, appearance[board ^ 1U]) == -1);
            assert(tank->words.words[53] == 0 && tank->words.words[56] == 0);
            assert(tank->words.words[42] == sizes[board]);
            script_engine_close(&tank->engine);
        }
        scene2d_fb_render_pack_dirty(&framebuffers[guest], &packs[guest], &tanks[guest].words, 1900, NULL);
        assert(memcmp(backgrounds[guest], backgrounds[owner], sizeof(backgrounds[owner])) != 0);
    }
    puts("standard visits: both directions, shared host layout, same-species fish, exact growth and crossing");
}

int main(int argc, char **argv)
{
    assert(argc == 6);
    test_car_game_reuse(argv[1]);
    test_aquarium_hybrid_and_exactly_once(argv[2], argv[3]);
    test_vm_closed_reopen_recovery(argv[2], argv[3]);
    test_smooth_blend_and_async_budget(argv[2]);
    test_dirty_rect_pixel_equivalence(argv[2], argv[3]);
    test_sprite_pack_blitter_and_equivalence(argv[4]);
    test_default_visitor_fish_without_peer_telemetry(argv[2]);
    test_standard_visit_appearance(argv[2], argv[4], argv[5]);
    return 0;
}
