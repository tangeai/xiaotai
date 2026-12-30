#include "starter_script_app.h"

#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sha/sha_core.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef CONFIG_STARTER_LUA_APP
#include "xiaotai_lua_app.h"
#include <stdatomic.h>
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
#include "config_store.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_private/esp_clk.h"
#include "esp_app_desc.h"
#include "freertos/idf_additions.h"
#include "xiaotai_script_engine.h"
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
#include "xiaotai_script_scene.h"
#endif
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
#include "xiaotai_scene2d.h"
static EXT_RAM_BSS_ATTR scene2d_runtime_t s_scene2d;
static uint32_t scene2d_device_seed(void);
static void scene2d_seed_package_tracks(const lua_app_checkpoint_t *initial);
#endif
#include "starter_runtime.h"
#include "starter_script_profile.h"
#define SCRIPT_NAMESPACE "scriptdual"
extern const uint8_t aquarium_default_start[] asm("_binary_aquarium_default_xsa_start");
extern const uint8_t aquarium_default_end[] asm("_binary_aquarium_default_xsa_end");
extern const uint8_t aquarium_builtin_start[] asm("_binary_aquarium_builtin_luac_start");
extern const uint8_t aquarium_builtin_end[] asm("_binary_aquarium_builtin_luac_end");
typedef struct {
    script_engine_t engine;
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
    void *arena;
#endif
} active_app_t;
static script_host_pointer_t s_pointer;
static script_host_input_queue_t s_touch_queue;
static TaskHandle_t s_script_task;
static bool s_script_paused,s_script_fault,s_loading,s_pause_pending,s_touch_overflow;
static atomic_bool s_exit_requested;
static lua_app_request_t s_last_consent;
static uint32_t s_dispatched_invite;
enum {
    SCRIPT_LOADER_IDLE, SCRIPT_LOADER_QUEUED, SCRIPT_LOADER_READY, SCRIPT_LOADER_CANCELED,
    SCRIPT_LOADER_ACTIVE, SCRIPT_FRAME_QUEUED, SCRIPT_FRAME_CLAIMED, SCRIPT_FRAME_RUNNING,
    SCRIPT_FRAME_REVOKED, SCRIPT_FRAME_READY,
};
enum { SCRIPT_STACK_BYTES=16*1024 };
enum { SCRIPT_DETAIL_SPARSE, SCRIPT_DETAIL_ALL, SCRIPT_DETAIL_OFF };
static atomic_uint s_frame_detail;
static TaskHandle_t s_loader_task;
static atomic_uint s_loader;
/* The display owns cached package pointers until detach. The loader may
 * finish a cancelled open afterwards, so a writer also checks loader state. */
enum { SCRIPT_PACKAGE_IDLE, SCRIPT_PACKAGE_DISPLAY, SCRIPT_PACKAGE_WRITER };
static atomic_uint s_package_owner;
static uint64_t s_load_queued,s_load_done,s_load_wait_us,s_load_handoff_us,s_startup_limit_us;
static uint64_t s_load_submit_us;
static void arm_script_handoff(void);
static uint32_t s_script_entry,s_startup_touch_epoch;
static bool s_startup_retried, s_load_retry;
static lua_app_result_t s_load_result;
static lua_app_package_t s_load_program;
static script_load_stats_t s_last_load;
static script_frame_timing_t s_prepared_timing;
typedef struct {
    lua_app_input_t input;
    char names[8][32];
    int32_t words[LUA_APP_SAVE_WORDS];
    uint32_t entry, package, session, touch;
    unsigned runtime_state;
} script_startup_input_t;
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
static EXT_RAM_BSS_ATTR script_startup_input_t s_startup_input;
#else
static script_startup_input_t s_startup_input;
#endif

typedef struct {
    script_frame_scope_t scope;
    lua_app_input_t input;
    char names[8][32];
    int32_t words[LUA_APP_SAVE_WORDS];
    uint64_t queued, deadline;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    bool checkpoint_job;
    bool render_only;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    bool recovery_only;
#endif
    bool has_touch;
    script_host_touch_t touch;
    unsigned cpu_remaining;
    bool business_has_cpu;
    uint64_t business_cpu_us, business_wall_us;
#endif
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    unsigned comparison_mode;
    uint32_t comparison_id;
    unsigned replay_index;
#endif
} script_frame_job_t;
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
static EXT_RAM_BSS_ATTR script_frame_job_t s_frame_job;
#else
static script_frame_job_t s_frame_job;
#endif
static uint32_t s_frame_sequence;
/* One owner in each stage. The queue cannot be reused before worker release.
 * Stamps are microseconds since submission plus one; zero means unobserved. */
static struct {
    atomic_uint claimed, entered, returned, cutoff, released;
} s_frame_trace;
typedef struct {
    uint32_t sequence, entry;
    unsigned claimed, entered, returned, cutoff, released;
} script_frame_trace_sample_t;
static EXT_RAM_BSS_ATTR struct {
    script_frame_scope_t scope;
    script_frame_timing_t timing;
    lua_app_result_t result;
    uint64_t started;
    bool skipped;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    bool vm_closed;
#endif
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    uint32_t empty_cpu_us, empty_wall_us;
#endif
} s_frame_result;
static EXT_RAM_BSS_ATTR struct {
    uint64_t done;
    unsigned start_core,end_core;
    bool near_detail;
    starter_script_profile_report_t clock;
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
    starter_script_switch_trace_t switches;
#endif
} s_worker_dispatch;
enum {
    SCRIPT_COST_NEAR_US=5000, SCRIPT_COST_ARM_US=4500, SCRIPT_COST_DETAIL_SPACING=8,
    SCRIPT_INPUT_TAIL=32,
};
static uint32_t s_last_frame_detail;
typedef struct {
    uint32_t sequence;
    int32_t ms, age;
    int16_t x,y;
    uint16_t flags;
} script_input_sample_t;
static EXT_RAM_BSS_ATTR script_input_sample_t s_input_tail[SCRIPT_INPUT_TAIL];
static unsigned s_worker_pressure;
static size_t s_worker_memory,s_worker_peak;
/* Worker output is separate from the display buffers. A canceled worker can
 * still be finishing after the UI cleared or replaced its canvas. */
static EXT_RAM_BSS_ATTR lua_app_frame_t s_prepared_frame;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
static bool s_checkpoint_entry;
static uint32_t s_checkpoint_first_sequence;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
enum {
    SCRIPT_RECOVERY_ATTEMPTS=2, SCRIPT_RECOVERY_WINDOW_US=3*SCRIPT_PUBLISH_US,
    SCRIPT_SCENE_RENDER_MIN_US=500,
};
typedef struct {
    uint64_t expires;
    unsigned attempts;
    bool needed;
} script_checkpoint_recovery_t;
static script_checkpoint_recovery_t s_checkpoint_recovery;
static EXT_RAM_BSS_ATTR scene_plan_t s_checkpoint_plan;
extern const uint8_t checkpoint_asset_start[] asm("_binary_aquarium_scene_luac_start");
extern const uint8_t checkpoint_asset_end[] asm("_binary_aquarium_scene_luac_end");
#else
static EXT_RAM_BSS_ATTR script_engine_t s_checkpoint_renderer;
#endif
static EXT_RAM_BSS_ATTR script_checkpoint_pending_t s_checkpoint_input;
static EXT_RAM_BSS_ATTR lua_app_checkpoint_t s_checkpoint_scene,s_checkpoint_proposal;
extern const uint8_t checkpoint_package_start[] asm("_binary_aquarium_checkpoint_xsa_start");
extern const uint8_t checkpoint_package_end[] asm("_binary_aquarium_checkpoint_xsa_end");
extern const uint8_t checkpoint_business_start[] asm("_binary_aquarium_business_luac_start");
extern const uint8_t checkpoint_business_end[] asm("_binary_aquarium_business_luac_end");
#ifndef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
extern const uint8_t checkpoint_render_start[] asm("_binary_aquarium_render_luac_start");
extern const uint8_t checkpoint_render_end[] asm("_binary_aquarium_render_luac_end");
#endif
#endif
static bool s_active_rom_entry;
static bool s_visual_deferred_last;
static struct {
    uint32_t samples, missing, cpu_max_us, draw_max_us, frame_max_us;
    uint32_t queue_max_us,ready_max_us,receive_max_us,publish_max_us,above_target,detail_frames;
    uint32_t binding_max_us,gc_max_us,template_max_us,template_builds;
    uint32_t visual_deferrals;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    uint32_t checkpoint_samples,checkpoint_missing,checkpoint_pressure_frames;
    uint32_t checkpoint_cpu_max_us,checkpoint_wall_max_us;
#endif
    size_t memory,peak;
} s_frame_profile;

static bool loader_canceled(void)
{
    return atomic_load(&s_loader)==SCRIPT_LOADER_CANCELED;
}
#else
#define SCRIPT_NAMESPACE "luaapp"
typedef lua_app_t active_app_t;
#endif
#define APP_PACKAGE_MAX LUA_APP_PACKAGE_MAX
typedef lua_app_package_t app_package_t;
typedef lua_app_shape_t app_shape_t;
typedef lua_app_frame_t app_frame_t;
typedef lua_app_input_t app_input_t;
static active_app_t s_vm;
static int32_t s_words[LUA_APP_SAVE_WORDS];
#else
#define SCRIPT_NAMESPACE "scriptapp"
#define APP_PACKAGE_MAX XAP_PACKAGE_MAX
typedef xap_program_t app_package_t;
typedef xap_shape_t app_shape_t;
typedef xap_frame_t app_frame_t;
typedef xap_input_t app_input_t;
#endif
#define SCRIPT_PERIOD_MS 33U
#define SCRIPT_MIN_UPDATE_US 30000U
#define SCRIPT_WALL_MISS_LIMIT 3U
#define SCRIPT_SEND_US 200000U
#define SCRIPT_SAVE_US 5000000U

typedef struct {
    uint32_t generation;
    uint16_t size;
    uint8_t digest[32];
    uint8_t bytes[APP_PACKAGE_MAX];
} script_record_t;

typedef struct {
    char id[XAP_ID_SIZE];
    int32_t words[XAP_SAVE_WORDS];
} script_save_t;

static const char *const package_keys[SCRIPT_ROUTES][2] = {
    {"local0", "local1"}, {"companion0", "companion1"},
};
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
static const char *const state_keys[SCRIPT_ROUTES] = {"localstate", "peerstate"};
#endif
static const char *const TAG = "script_app";
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
static EXT_RAM_BSS_ATTR script_record_t s_cached[SCRIPT_ROUTES];
#else
static script_record_t s_cached[SCRIPT_ROUTES];
#endif
static script_record_t s_upload;
static uint32_t s_rejected_generation[SCRIPT_ROUTES];
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static uint32_t s_max_generation[SCRIPT_ROUTES];
typedef struct {
    char version[32];
    uint8_t digest[32];
    uint32_t generation;
} script_quarantine_t;
static script_quarantine_t s_quarantine;
static QueueHandle_t s_quarantine_queue;
#endif
static uint8_t s_slot[SCRIPT_ROUTES];
static starter_script_route_t s_upload_route;
#ifdef CONFIG_STARTER_LUA_APP
static bool s_rollback_upload;
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
static atomic_bool s_lua_trial;
#endif
#endif
static bool s_upload_open,s_ready,s_has_frame;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static bool s_companion_enabled=true;
#else
static bool s_companion_enabled;
#endif
static app_package_t s_program;
#ifndef CONFIG_STARTER_LUA_APP
static xap_state_t s_state;
#define s_words s_state.registers
#endif
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
static EXT_RAM_BSS_ATTR app_frame_t s_frames[2];
#else
static app_frame_t s_frames[2];
#endif
static const starter_script_channel_t *s_channel;
static lv_obj_t *s_canvas;
static starter_script_route_t s_route;
static unsigned s_front;
static app_input_t s_input;
static uint64_t s_started_us, s_last_step_us, s_next_send_us, s_next_save_us[SCRIPT_ROUTES];
static uint32_t s_steps, s_max_step_us, s_failures;
static uint32_t s_wall_streak, s_wall_drops, s_max_attempt_us;
static script_save_t s_saved[SCRIPT_ROUTES];
static QueueHandle_t s_save_queue[SCRIPT_ROUTES];
static TaskHandle_t s_save_task;
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
static bool s_installing[SCRIPT_ROUTES];
#endif

static uint64_t now_us(void *unused)
{
    (void)unused;
    return esp_timer_get_time();
}

#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
#include "starter_script_compare.inc"
#endif

#if defined(CONFIG_STARTER_DUAL_SCRIPT_APP) && !defined(XIAOTAI_SCRIPT_LUA_ONLY)
static void *script_stack_top(void)
{
    uintptr_t low=(uintptr_t)xTaskGetStackStart(NULL);
    uintptr_t sp=(uintptr_t)esp_cpu_get_sp();
    uintptr_t high=low+SCRIPT_STACK_BYTES;
    return sp>low && sp<high?(void *)high:NULL;
}
#endif

#ifdef CONFIG_STARTER_LUA_APP
static lua_app_result_t open_app(active_app_t *app,const lua_app_package_t *package)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    app->engine.load=(script_load_stats_t){0};
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
    void *top=NULL;
    if (package->engine==SCRIPT_HOST_PYTHON) {
        top=script_stack_top();
        if (!top) return LUA_APP_INVALID;
        app->arena=heap_caps_malloc(LUA_APP_MEMORY_MAX,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if (!app->arena) return LUA_APP_MEMORY;
    }
#endif
    bool sampled=starter_script_profile_begin();
    app->engine.probe_cpu=sampled?starter_script_profile_us:NULL;
    if (package->engine==SCRIPT_HOST_LUA && !package->builtin_bytecode && !app->engine.compile_cpu_us)
        app->engine.compile_cpu_us=SCRIPT_PACKAGE_COMPILE_US;
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
    lua_app_result_t result=script_engine_open(&app->engine,package,now_us,NULL,NULL,NULL);
#else
    lua_app_result_t result=script_engine_open(&app->engine,package,now_us,NULL,app->arena,top);
#endif
    if (sampled) {
        const starter_script_profile_report_t clock=starter_script_profile_report();
        starter_script_profile_end();
        ESP_LOGI(TAG,"script-open-clock result=%s raw-residency-us=%" PRIu32 " tick-us=%" PRIu32
                 " probe-cycles=%" PRIu32 " reads=%" PRIu32,
                 lua_app_result_name(result),clock.residency_us,clock.tick_us,clock.probe_cycles,clock.probe_reads);
    }
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
    if (result!=LUA_APP_OK) {
        free(app->arena);
        app->arena=NULL;
    }
#endif
    return result;
#else
    return lua_app_open(app,package,now_us,NULL);
#endif
}

static lua_app_result_t step_app(active_app_t *app,const lua_app_input_t *input,
                                 const int32_t words[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    return script_engine_step(&app->engine,input,words,frame);
#else
    return lua_app_step(app,input,words,frame);
#endif
}

static void close_app(active_app_t *app)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    script_engine_close(&app->engine);
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
    free(app->arena);
    app->arena=NULL;
#endif
#else
    lua_app_close(app);
#endif
}

static size_t app_used(const active_app_t *app)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    return script_engine_used(&app->engine);
#else
    return app->bytes;
#endif
}

static size_t app_peak(const active_app_t *app)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    return script_engine_peak(&app->engine);
#else
    return app->peak;
#endif
}
#endif

#ifndef CONFIG_STARTER_LUA_APP
static void log_step_budget(const char *action, const char *id, xap_step_result_t result,
                            const xap_step_stats_t *stats)
{
    static const char *const reasons[] = {
        [XAP_STEP_INVALID_PROGRAM] = "invalid-program",
        [XAP_STEP_INSTRUCTION_BUDGET] = "instructions",
        [XAP_STEP_SHAPE_BUDGET] = "shapes",
        [XAP_STEP_PIXEL_BUDGET] = "pixels",
        [XAP_STEP_CPU_BUDGET] = "cpu-budget",
        [XAP_STEP_WALL_BUDGET] = "wall-deadline",
    };
    char cpu[24] = "na";
    if (stats->has_cpu) snprintf(cpu, sizeof(cpu), "%" PRIu64, stats->cpu_us);
    ESP_LOGW(TAG, "%s %.6s reason=%s instructions=%u shapes=%u pixels=%" PRIu32
             " wall-us=%" PRIu64 " cpu-us=%s", action, id, reasons[result],
             stats->instructions, stats->shapes, stats->pixels, stats->wall_us, cpu);
}

static bool record_step_result(xap_step_result_t result, const xap_step_stats_t *stats)
{
    if (stats->wall_us > s_max_attempt_us)
        s_max_attempt_us = stats->wall_us > UINT32_MAX ? UINT32_MAX : (uint32_t)stats->wall_us;
    if (result == XAP_STEP_OK) {
        s_wall_streak = 0;
        return true;
    }
    if (result == XAP_STEP_WALL_BUDGET) {
        ++s_wall_drops;
        // A wall miss may include scheduling time. Keep the last committed
        // frame and let the next regular tick try again. Persistent misses stop.
        if (++s_wall_streak < SCRIPT_WALL_MISS_LIMIT) {
            if (s_wall_drops == 1) log_step_budget("wall-drop", s_program.id, result, stats);
            return true;
        }
    }
    ++s_failures;
    log_step_budget("stopped", s_program.id, result, stats);
    return false;
}

#endif
static bool parse(app_package_t *program, const uint8_t *data, size_t size)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    return script_host_parse(program,data,size);
#elif defined(CONFIG_STARTER_LUA_APP)
    return lua_app_package(program, data, size);
#else
    return xap_open(program, data, size);
#endif
}

static bool verify(const script_record_t *record, size_t bytes, app_package_t *program)
{
    uint8_t digest[32];
    if (record->size > APP_PACKAGE_MAX ||
        bytes != offsetof(script_record_t, bytes) + record->size ||
        !parse(program, record->bytes, record->size)) return false;
    esp_sha(SHA2_256, record->bytes, record->size, digest);
    return !memcmp(record->digest, digest, sizeof(digest));
}

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static bool quarantined(const script_record_t *record)
{
    return record->generation && record->generation==s_quarantine.generation &&
        !strncmp(s_quarantine.version,esp_app_get_description()->version,sizeof(s_quarantine.version)) &&
        !memcmp(record->digest,s_quarantine.digest,sizeof(record->digest));
}
#endif

#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
static bool is_checkpoint_source(const lua_app_package_t *program);
#endif

static void load_cached_package(nvs_handle_t handle, starter_script_route_t route)
{
    for (unsigned slot = 0; slot < 2; ++slot) {
        size_t bytes = sizeof(s_upload);
        app_package_t program;
        if (nvs_get_blob(handle, package_keys[route][slot], &s_upload, &bytes) != ESP_OK ||
            !verify(&s_upload, bytes, &program)) continue;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        if (s_upload.generation>s_max_generation[route]) s_max_generation[route]=s_upload.generation;
        if (quarantined(&s_upload)) continue;
#endif
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
        if (route == SCRIPT_COMPANION && !is_checkpoint_source(&program)) {
            ESP_LOGI(TAG, "retained aquarium slot=%u generation=%" PRIu32 " revision=%u; different checkpoint package",
                     slot, s_upload.generation, program.revision);
            continue;
        }
#endif
        if (s_upload.generation<=s_cached[route].generation) continue;
        s_cached[route] = s_upload;
        s_slot[route] = slot;
    }
}

static esp_err_t store(const char *key, const void *bytes, size_t size)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (!esp_task_stack_is_sane_cache_disabled() || !esp_ptr_internal(bytes))
        return ESP_ERR_INVALID_STATE;
#endif
    nvs_handle_t handle;
    esp_err_t status = nvs_open(SCRIPT_NAMESPACE, NVS_READWRITE, &handle);
    if (status == ESP_OK) {
        status = nvs_set_blob(handle, key, bytes, size);
        if (status == ESP_OK) status = nvs_commit(handle);
        nvs_close(handle);
    }
    return status;
}

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static void save_key(char key[9], const char id[XAP_ID_SIZE])
{
    memcpy(key, "s_", 2);
    memcpy(key + 2, id, XAP_ID_SIZE);
    key[8] = 0;
}

static uint64_t startup_wait_us(void)
{
    return s_startup_limit_us;
}
#include "starter_script_save.inc"

#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static uint64_t scene_startup_wait_us(bool active_call)
{
    /* Starting an aquarium after TiRTC connects competes with initial media
     * work. Bound the complete cold load with the existing startup window. */
    return active_call ? SCRIPT_LOAD_WAIT_US : SCRIPT_PUBLISH_US;
}

static bool scene_startup_call_state(starter_runtime_state_t state)
{
    return state == STARTER_RUNTIME_CALL_INCOMING ||
           state == STARTER_RUNTIME_CALL_CONNECTING || state == STARTER_RUNTIME_CALL_ACTIVE;
}

static bool scene_startup_call_scope_changed(starter_runtime_state_t before, uint32_t old_session,
                                             starter_runtime_state_t after, uint32_t new_session)
{
    if (before == after) return false;
    if (before == STARTER_RUNTIME_WAITING && scene_startup_call_state(after)) {
        const uint32_t next = old_session == UINT32_MAX ? 1U : old_session + 1U;
        return new_session == old_session || new_session == next;
    }
    return scene_startup_call_state(before) && old_session == new_session &&
           (after == STARTER_RUNTIME_WAITING ||
            (before != STARTER_RUNTIME_CALL_ACTIVE && scene_startup_call_state(after)));
}

static uint64_t scene_startup_worker_deadline(uint64_t queued, uint64_t started, uint64_t budget)
{
    const uint64_t wall_deadline = queued + budget;
    const uint64_t execution_deadline = started + SCRIPT_PUBLISH_US;
    return wall_deadline < execution_deadline ? wall_deadline : execution_deadline;
}

static bool scene_startup_retry_allowed(bool active_call, bool retried,
                                        lua_app_result_t result, bool late)
{
    return active_call && !retried &&
           (result == LUA_APP_EXPIRED || (late && result == LUA_APP_OK));
}
#endif

static bool load_default_package(script_record_t *record)
{
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    const uint8_t *source = checkpoint_package_start;
    const size_t length = (size_t)(checkpoint_package_end - source);
#else
    const uint8_t *source = aquarium_default_start;
    const size_t length = (size_t)(aquarium_default_end - source);
#endif
    app_package_t package;
    if (length > sizeof(record->bytes) || !parse(&package, source, length)) return false;
    record->generation=1;
    record->size=length;
    memcpy(record->bytes,source,length);
    esp_sha(SHA2_256,record->bytes,length,record->digest);
    return true;
}

static bool is_rom_package(const script_record_t *record)
{
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    const uint8_t *source = checkpoint_package_start;
    const size_t length = (size_t)(checkpoint_package_end - source);
#else
    const uint8_t *source = aquarium_default_start;
    const size_t length = (size_t)(aquarium_default_end - source);
#endif
    return record->size == length && !memcmp(record->bytes, source, length);
}

static void select_rom_program(lua_app_package_t *program)
{
    program->source=(const char *)aquarium_builtin_start;
    program->length=(size_t)(aquarium_builtin_end-aquarium_builtin_start);
    program->expanded_length=0;
    program->builtin_bytecode=true;
}

/* The installed package keeps its identity, revision and permissions. */
static bool eligible_aquarium_rom(const lua_app_package_t *program)
{
    const unsigned rom_permissions=SCRIPT_HOST_RTC | SCRIPT_HOST_AUDIO | SCRIPT_HOST_AI |
                                   SCRIPT_HOST_EVENTS | SCRIPT_HOST_KEYS;
    return !program->builtin_bytecode && program->engine==SCRIPT_HOST_LUA &&
        program->entry==SCRIPT_HOST_AQUARIUM &&
        !memcmp(program->id,"aquarm",sizeof(program->id)) &&
        !(program->permissions & ~rom_permissions);
}

static bool match_packed_aquarium_rom(const lua_app_package_t *program)
{
    if (!eligible_aquarium_rom(program) || program->expanded_length!=XIAOTAI_AQUARIUM_SOURCE_BYTES)
        return false;
    lua_app_package_t rom;
    const size_t size=(size_t)(aquarium_default_end-aquarium_default_start);
    /* Compare the complete encoding with the package generated from the same
     * source as the ROM chunk. A different encoding still gets its expanded
     * SHA checked. The record has already passed its independent package SHA. */
    return script_host_parse(&rom,aquarium_default_start,size) &&
        rom.expanded_length==program->expanded_length && rom.length==program->length &&
        !memcmp(rom.source,program->source,rom.length);
}

static bool resolve_aquarium_rom(lua_app_package_t *expanded)
{
    if (!eligible_aquarium_rom(expanded) || expanded->length!=XIAOTAI_AQUARIUM_SOURCE_BYTES)
        return false;
    static const char expected[]=XIAOTAI_AQUARIUM_SOURCE_SHA256;
    static const char hex[]="0123456789abcdef";
    uint8_t digest[32]={0};
    _Static_assert(sizeof(expected)==2*sizeof(digest)+1,"SHA-256 hex digest");
    esp_sha(SHA2_256,(const uint8_t *)expanded->source,expanded->length,digest);
    for (unsigned i=0;i<sizeof(digest);++i)
        if (hex[digest[i]>>4]!=expected[2*i] || hex[digest[i]&15]!=expected[2*i+1])
            return false;
    select_rom_program(expanded);
    return true;
}

#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
static bool is_checkpoint_source(const lua_app_package_t *program)
{
    lua_app_package_t bundled;
    if (program->builtin_bytecode ||
        !script_host_parse(&bundled,checkpoint_package_start,checkpoint_package_end-checkpoint_package_start))
        return false;
    return program->engine==bundled.engine && program->entry==bundled.entry &&
           program->revision==bundled.revision && program->permissions==bundled.permissions &&
           program->expanded_length==bundled.expanded_length && program->length==bundled.length &&
           !memcmp(program->id,bundled.id,sizeof(bundled.id)) &&
           !memcmp(program->source,bundled.source,bundled.length);
}

static bool checkpoint_worker_canceled(void)
{
    const unsigned stage=atomic_load(&s_loader);
    return stage==SCRIPT_LOADER_CANCELED || stage==SCRIPT_FRAME_REVOKED;
}

static lua_app_result_t open_checkpoint_role(script_engine_t *engine,const lua_app_package_t *source,
    lua_app_checkpoint_role_t role,uint64_t deadline,bool (*canceled)(void))
{
    lua_app_package_t program=*source;
    if (role==LUA_APP_CHECKPOINT_RENDER) {
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        return LUA_APP_INVALID;
#else
        program.source=(const char *)checkpoint_render_start;
        program.length=checkpoint_render_end-checkpoint_render_start;
#endif
    } else {
        program.source=(const char *)checkpoint_business_start;
        program.length=checkpoint_business_end-checkpoint_business_start;
    }
    program.builtin_bytecode=true;
    program.expanded_length=0;
    engine->checkpoint_role=role;
    engine->deadline_us=deadline;
    engine->is_canceled=canceled;
    return script_engine_open(engine,&program,now_us,NULL,NULL,NULL);
}
#endif

#endif

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static void reject_package(starter_script_route_t route,lua_app_result_t reason)
{
    s_rejected_generation[route]=s_cached[route].generation;
    /* Heap admission or a wall miss may be temporary. Stay native for this
     * boot without quarantining a package across reboots. */
    if (route!=SCRIPT_COMPANION || reason==LUA_APP_MEMORY || reason==LUA_APP_TIME ||
        reason==LUA_APP_CPU_TIME || reason==LUA_APP_EXPIRED || reason==LUA_APP_STARTUP_EFFECT) return;
    const script_record_t *record=&s_cached[route];
    snprintf(s_quarantine.version,sizeof(s_quarantine.version),"%s",esp_app_get_description()->version);
    memcpy(s_quarantine.digest,record->digest,sizeof(record->digest));
    s_quarantine.generation=record->generation;
    xQueueOverwrite(s_quarantine_queue,&s_quarantine);
    xTaskNotifyGive(s_save_task);
}

static void close_worker_vm(void)
{
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    script_engine_close(&s_compare_empty);
    script_engine_close(&s_compare_replay);
#endif
    if (atomic_exchange(&s_exit_requested,false) && s_vm.engine.language
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
        && s_vm.engine.checkpoint_role==LUA_APP_CHECKPOINT_LEGACY
#endif
        ) {
        const lua_app_input_t input={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_EXIT};
        const int32_t words[LUA_APP_SAVE_WORDS]={0};
        (void)step_app(&s_vm,&input,words,&s_prepared_frame);
    }
    close_app(&s_vm);
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
#ifndef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    script_engine_close(&s_checkpoint_renderer);
    s_checkpoint_renderer=(script_engine_t){0};
#endif
    s_vm.engine.checkpoint_role=LUA_APP_CHECKPOINT_LEGACY;
#endif
    atomic_store(&s_loader,SCRIPT_LOADER_IDLE);
}

static void publish_worker_result(unsigned expected,unsigned ready)
{
    s_worker_memory=app_used(&s_vm);
    s_worker_peak=app_peak(&s_vm);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    if (s_vm.engine.checkpoint_role==LUA_APP_CHECKPOINT_BUSINESS) {
        s_worker_memory+=sizeof(s_checkpoint_plan);
        s_worker_peak+=sizeof(s_checkpoint_plan);
    }
#elif defined(CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM)
    s_worker_memory+=script_engine_used(&s_checkpoint_renderer);
    s_worker_peak+=script_engine_peak(&s_checkpoint_renderer);
#endif
    if (!atomic_compare_exchange_strong(&s_loader,&expected,ready)) close_worker_vm();
}

static void publish_startup(void)
{
    publish_worker_result(SCRIPT_LOADER_QUEUED,SCRIPT_LOADER_READY);
}

static unsigned frame_stamp(uint64_t now)
{
    return (unsigned)(now-s_frame_job.queued)+1;
}

static script_frame_trace_sample_t frame_trace_sample(void)
{
    return (script_frame_trace_sample_t){
        s_frame_job.scope.sequence,s_frame_job.scope.entry,
        atomic_load(&s_frame_trace.claimed),atomic_load(&s_frame_trace.entered),
        atomic_load(&s_frame_trace.returned),atomic_load(&s_frame_trace.cutoff),
        atomic_load(&s_frame_trace.released),
    };
}

static void log_frame_stage(const char *event,unsigned stage,script_frame_trace_sample_t trace)
{
    ESP_LOGW(TAG,"script-frame-stage seq=%" PRIu32 " entry=%" PRIu32 " event=%s stage=%u"
             " claim=%u enter=%u return=%u cutoff=%u release=%u (us+1)",
             trace.sequence,trace.entry,event,stage,trace.claimed,trace.entered,trace.returned,
             trace.cutoff,trace.released);
}

static void trace_frame_stage(const char *event,unsigned stage)
{
    script_frame_trace_sample_t trace=frame_trace_sample();
    if (stage==SCRIPT_FRAME_REVOKED) trace.entered=0;
    log_frame_stage(event,stage,trace);
}

#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static bool checkpoint_business_can_start(uint64_t now,uint64_t cutoff)
{
    /* Business must hand off to the UI and then the renderer. Do not start
     * a new business proposal with less than one normal update interval
     * left. The CPU quota and the original publication deadline still apply. */
    return now<cutoff && cutoff-now>=SCRIPT_MIN_UPDATE_US;
}
#endif

static bool admit_steady_vm(void)
{
    const uint64_t cutoff=script_frame_commit_deadline(s_frame_job.deadline);
    /* Prevent a local task switch between the final clock sample and the
     * ownership transfer. The other core can still win revocation via CAS. */
    const UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    const uint64_t entered=now_us(NULL);
    bool admitted=false;
    if (entered<cutoff
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        && (!s_frame_job.checkpoint_job || s_frame_job.render_only || s_frame_job.recovery_only ||
            checkpoint_business_can_start(entered,cutoff))
#endif
       ) {
        unsigned expected=SCRIPT_FRAME_CLAIMED;
        /* A RUNNING witness must already include its admission stamp. A
         * revocation log never treats this staged value as admission. */
        atomic_store(&s_frame_trace.entered,frame_stamp(entered));
        admitted=atomic_compare_exchange_strong(&s_loader,&expected,SCRIPT_FRAME_RUNNING);
        if (!admitted) atomic_store(&s_frame_trace.entered,0);
    }
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
    return admitted;
}

static void left_steady_vm(void)
{
    atomic_store(&s_frame_trace.returned,frame_stamp(now_us(NULL)));
}

#ifdef XIAOTAI_SCRIPT_LUA_ONLY
static void log_worker_switches(uint32_t sequence,uint32_t entry,
                                const starter_script_switch_trace_t *trace)
{
    char spans[580]={0};
    size_t used=0;
    for (unsigned i=0;i<trace->count;++i) {
        const starter_script_switch_span_t *span=&trace->span[i];
        const int added=snprintf(spans+used,sizeof(spans)-used,
            "%s%s@%" PRIxPTR ":%" PRIu32 "+%" PRIu32,
            i?",":"",starter_script_profile_task_label(span->handle),span->handle,span->at_us,span->span_us);
        if (added<0 || (size_t)added>=sizeof(spans)-used) break;
        used+=(size_t)added;
    }
    ESP_LOGW(TAG,"script-switch-trace seq=%" PRIu32 " entry=%" PRIu32
        " core=1 window-us=%" PRIu32 " count=%u overflow=%" PRIu32 " overflow-us=%" PRIu32
        " longest=%s@%" PRIxPTR ":%" PRIu32 "+%" PRIu32 " spans=%s",
        sequence,entry,trace->window_us,trace->count,trace->overflow,trace->overflow_us,
        starter_script_profile_task_label(trace->longest.handle),trace->longest.handle,
        trace->longest.at_us,trace->longest.span_us,spans);
}
#endif

static void publish_steady_result(void)
{
    s_worker_memory=app_used(&s_vm);
    s_worker_peak=app_peak(&s_vm);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    if (s_frame_job.checkpoint_job) {
        s_worker_memory+=sizeof(s_checkpoint_plan);
        s_worker_peak+=sizeof(s_checkpoint_plan);
    }
#elif defined(CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM)
    s_worker_memory+=script_engine_used(&s_checkpoint_renderer);
    s_worker_peak+=script_engine_peak(&s_checkpoint_renderer);
#endif
    atomic_store(&s_frame_trace.released,frame_stamp(now_us(NULL)));
    unsigned stage=atomic_load(&s_loader);
    for (;;) {
        if (stage!=SCRIPT_FRAME_CLAIMED && stage!=SCRIPT_FRAME_RUNNING && stage!=SCRIPT_FRAME_REVOKED) {
            /* Preserve this record even if a new entry starts once the old
             * worker has closed its VM and relinquished the mailbox. */
            const uint64_t queued=s_frame_job.queued;
            script_frame_trace_sample_t trace=frame_trace_sample();
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
            const starter_script_switch_trace_t switches=s_worker_dispatch.switches;
#endif
            close_worker_vm();
            trace.released=(unsigned)(now_us(NULL)-queued)+1;
            log_frame_stage("worker-closed",stage,trace);
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
            log_worker_switches(trace.sequence,trace.entry,&switches);
#endif
            return;
        }
        if (stage==SCRIPT_FRAME_REVOKED) {
            const script_frame_trace_sample_t trace=frame_trace_sample();
            if (atomic_compare_exchange_strong(&s_loader,&stage,SCRIPT_FRAME_READY)) {
                log_frame_stage("worker-release",SCRIPT_FRAME_REVOKED,trace);
                return;
            }
        } else if (atomic_compare_exchange_strong(&s_loader,&stage,SCRIPT_FRAME_READY)) {
            return;
        }
    }
}

#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static void recover_checkpoint_worker(bool sampled)
{
    script_frame_timing_t *timing=&s_frame_result.timing;
    *timing=(script_frame_timing_t){.reopened=true,.quota_us=SCRIPT_WORK_CPU_US};
    s_frame_result.result=LUA_APP_EXPIRED;
    if (!sampled) {
        s_frame_result.result=LUA_APP_CPU_TIME;
        return;
    }
    if (!admit_steady_vm()) {
        timing->expiry=SCRIPT_EXPIRY_BEFORE_CALL;
        return;
    }
    const uint64_t start=now_us(NULL);
    const uint64_t cutoff=script_frame_commit_deadline(s_frame_job.deadline);
    script_engine_t *engine=&s_vm.engine;
    script_engine_close(engine);
    engine->probe_cpu=starter_script_profile_us;
    engine->checkpoint_reopen_cpu_us=SCRIPT_WORK_CPU_US;
    lua_app_result_t result=open_checkpoint_role(engine,&s_load_program,LUA_APP_CHECKPOINT_BUSINESS,
        cutoff,checkpoint_worker_canceled);
    engine->checkpoint_reopen_cpu_us=0;
    uint64_t cpu=starter_script_profile_us(NULL);
    bool valid=!engine->load.cpu_missing &&
        engine->load.total_cpu_start!=SCRIPT_CPU_UNAVAILABLE && cpu!=SCRIPT_CPU_UNAVAILABLE &&
        cpu>=engine->load.total_cpu_start;
    for (unsigned phase=0;phase<SCRIPT_LOAD_PHASES;++phase)
        valid=valid && engine->load.cpu_us[phase]!=SCRIPT_CPU_UNAVAILABLE;
    if (result==LUA_APP_OK && (!valid || cpu>SCRIPT_WORK_CPU_US)) result=LUA_APP_CPU_TIME;
    if (result==LUA_APP_OK && (now_us(NULL)>=cutoff || checkpoint_worker_canceled())) result=LUA_APP_EXPIRED;
    if (result!=LUA_APP_OK) {
        script_engine_close(engine);
        if (valid) {
            const uint64_t finished=starter_script_profile_us(NULL);
            valid=finished!=SCRIPT_CPU_UNAVAILABLE && finished>=cpu;
            cpu=finished;
        }
    }
    timing->has_cpu=timing->reopen_has_cpu=valid;
    timing->cpu_us=timing->reopen_cpu_us=valid?cpu:0;
    timing->wall_us=timing->reopen_wall_us=now_us(NULL)-start;
    s_frame_result.result=result;
    left_steady_vm();
}
#endif

static void step_checkpoint_worker(lua_app_input_t *input,bool sampled)
{
    const bool render=s_frame_job.render_only;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    if (s_frame_job.recovery_only) {
        recover_checkpoint_worker(sampled);
        return;
    }
    if (render) {
        s_prepared_frame=(lua_app_frame_t){0};
        if (!admit_steady_vm()) {
            s_frame_result.result=LUA_APP_EXPIRED;
            s_frame_result.timing=(script_frame_timing_t){.expiry=SCRIPT_EXPIRY_BEFORE_CALL};
            return;
        }
        s_frame_result.result=script_scene_render_bounded(&s_checkpoint_plan,&s_checkpoint_scene,input,
            &s_prepared_frame,s_frame_job.deadline,s_frame_job.cpu_remaining,now_us,
            sampled?starter_script_profile_us:NULL,checkpoint_worker_canceled,&s_frame_result.timing);
        left_steady_vm();
        return;
    }
    script_engine_t *engine=&s_vm.engine;
    if (!checkpoint_business_can_start(now_us(NULL),script_frame_commit_deadline(s_frame_job.deadline))) {
        s_prepared_frame=(lua_app_frame_t){0};
        s_frame_result.result=LUA_APP_EXPIRED;
        s_frame_result.timing=(script_frame_timing_t){.expiry=SCRIPT_EXPIRY_BEFORE_CALL};
        return;
    }
    if (!engine->lua.vm) {
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
        const uint64_t start=now_us(NULL);
        const uint64_t cutoff=script_frame_commit_deadline(s_frame_job.deadline);
        s_prepared_frame=(lua_app_frame_t){0};
        if (!admit_steady_vm()) {
            s_frame_result.result=LUA_APP_EXPIRED;
            s_frame_result.vm_closed=true;
            s_frame_result.timing=(script_frame_timing_t){.reopened=true,.expiry=SCRIPT_EXPIRY_BEFORE_CALL};
            return;
        }
        script_engine_close(engine);
        engine->probe_cpu=sampled?starter_script_profile_us:NULL;
        engine->checkpoint_reopen_cpu_us=0;
        const lua_app_result_t opened=open_checkpoint_role(engine,&s_load_program,
            LUA_APP_CHECKPOINT_BUSINESS,cutoff,checkpoint_worker_canceled);
        const uint64_t cpu=sampled?starter_script_profile_us(NULL):SCRIPT_CPU_UNAVAILABLE;
        bool valid=sampled && !engine->load.cpu_missing &&
            engine->load.total_cpu_start!=SCRIPT_CPU_UNAVAILABLE &&
            cpu!=SCRIPT_CPU_UNAVAILABLE && cpu>=engine->load.total_cpu_start;
        for (unsigned phase=0;phase<SCRIPT_LOAD_PHASES;++phase)
            valid=valid && engine->load.cpu_us[phase]!=SCRIPT_CPU_UNAVAILABLE;
        if (opened!=LUA_APP_OK) script_engine_close(engine);
        left_steady_vm();
        s_frame_result.timing=(script_frame_timing_t){
            .reopened=true,
            .reopen_has_cpu=valid,
            .reopen_cpu_us=valid?cpu:0,
            .reopen_wall_us=now_us(NULL)-start,
            .has_cpu=valid,
            .cpu_us=valid?cpu:0,
            .wall_us=now_us(NULL)-start,
            .expiry=SCRIPT_EXPIRY_BEFORE_CALL,
        };
        s_frame_result.vm_closed=!engine->lua.vm;
        s_frame_result.result=(opened==LUA_APP_OK && engine->lua.vm)?LUA_APP_EXPIRED:opened;
        return;
#else
        s_frame_result.result=LUA_APP_INVALID;
        return;
#endif
    }
#else
    script_engine_t *engine=render?&s_checkpoint_renderer:&s_vm.engine;
#endif
    engine->probe_cpu=sampled?starter_script_profile_us:NULL;
    unsigned quota=s_frame_job.cpu_remaining;
#ifndef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    script_frame_timing_t load={0};
    if (!engine->lua.vm) {
        script_engine_close(engine);
        const uint64_t begin=now_us(NULL);
        engine->checkpoint_reopen_cpu_us=quota;
        const lua_app_result_t opened=open_checkpoint_role(engine,&s_load_program,
             render?LUA_APP_CHECKPOINT_RENDER:LUA_APP_CHECKPOINT_BUSINESS,
             s_frame_job.deadline,checkpoint_worker_canceled);
        engine->checkpoint_reopen_cpu_us=0;
        const uint64_t cpu=sampled?starter_script_profile_us(NULL):SCRIPT_CPU_UNAVAILABLE;
        bool valid=sampled && !engine->load.cpu_missing &&
            engine->load.total_cpu_start!=SCRIPT_CPU_UNAVAILABLE &&
            cpu!=SCRIPT_CPU_UNAVAILABLE && cpu>=engine->load.total_cpu_start;
        for (unsigned phase=0;phase<SCRIPT_LOAD_PHASES;++phase)
            valid=valid && engine->load.cpu_us[phase]!=SCRIPT_CPU_UNAVAILABLE;
        load=(script_frame_timing_t){.reopened=true,.reopen_has_cpu=valid,
            .reopen_cpu_us=valid?cpu:0,.reopen_wall_us=now_us(NULL)-begin};
        const uint64_t reopen=valid?cpu:load.reopen_wall_us;
        if (opened!=LUA_APP_OK || (sampled && !valid) || reopen>=quota) {
            script_engine_close(engine);
            s_prepared_frame=(lua_app_frame_t){0};
            s_frame_result.result=opened!=LUA_APP_OK?opened:LUA_APP_CPU_TIME;
            /* A verified CPU overrun during a renderer reopen is also pure
             * visual work. A missing sample or other load error is different. */
            load.has_cpu=valid;
            load.cpu_us=load.reopen_cpu_us;
            load.wall_us=load.reopen_wall_us;
            load.quota_us=quota;
            load.render_cpu_aborted=render && valid && reopen>=quota &&
                s_frame_result.result==LUA_APP_CPU_TIME;
            s_frame_result.timing=load;
            return;
        }
        quota-=reopen;
    }
#endif
    engine->enter_vm=admit_steady_vm;
    engine->leave_vm=left_steady_vm;
    engine->checkpoint_cpu_us=quota;
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
    engine->async_cpu_us=SCENE2D_LUA_CPU_US;
#endif
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    /* This path selects only the exact bundled business bytecode. It keeps
     * its mutable application state in the checkpoint words, and effects
     * stay in the proposal until the UI accepts them. */
    engine->checkpoint_retain_clean_vm=true;
#endif
    s_frame_result.result=script_engine_checkpoint_step(engine,input,s_frame_job.words,
        &s_checkpoint_scene,render?NULL:&s_checkpoint_proposal,&s_prepared_frame,s_frame_job.deadline,
        &s_frame_result.timing);
#ifndef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    if (load.reopened) {
        script_frame_timing_t *timing=&s_frame_result.timing;
        timing->reopened=true;
        timing->reopen_has_cpu=load.reopen_has_cpu;
        timing->reopen_wall_us=load.reopen_wall_us;
        timing->reopen_cpu_us=load.reopen_cpu_us;
        timing->wall_us+=load.reopen_wall_us;
        timing->cpu_us+=load.reopen_cpu_us;
        if (timing->expiry==SCRIPT_EXPIRY_BEFORE_CALL) timing->has_cpu=load.reopen_has_cpu;
    }
#else
    s_frame_result.vm_closed=!engine->lua.vm;
    if (s_frame_result.result==LUA_APP_OK && !s_frame_result.timing.has_cpu)
        s_frame_result.result=LUA_APP_CPU_TIME;
#endif
    engine->enter_vm=NULL;
    engine->leave_vm=NULL;
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
    engine->async_cpu_us=0;
#endif
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    engine->checkpoint_retain_clean_vm=false;
#endif
}
#endif

static void prepare_steady_frame(void)
{
    unsigned expected=SCRIPT_FRAME_QUEUED;
    if (!atomic_compare_exchange_strong(&s_loader,&expected,SCRIPT_FRAME_CLAIMED)) return;
    s_frame_result.started=now_us(NULL);
    atomic_store(&s_frame_trace.claimed,frame_stamp(s_frame_result.started));
    s_worker_dispatch.start_core=esp_cpu_get_core_id();
    const uint32_t sequence=s_frame_job.scope.sequence;
    const bool previous_near=s_frame_result.scope.entry==s_frame_job.scope.entry &&
        s_frame_result.timing.has_cpu && s_frame_result.timing.cpu_us>=SCRIPT_COST_ARM_US;
    if (sequence==1) s_last_frame_detail=0;
    s_worker_dispatch.near_detail=false;
    s_frame_result.scope=s_frame_job.scope;
    s_frame_result.skipped=s_frame_result.started>=script_frame_commit_deadline(s_frame_job.deadline);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    s_frame_result.vm_closed=false;
#endif
    s_frame_result.timing=(script_frame_timing_t){0};
    s_frame_result.result=LUA_APP_EXPIRED;
    s_worker_dispatch.clock=(starter_script_profile_report_t){0};
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
    s_worker_dispatch.switches.count=s_worker_dispatch.switches.window_us=0;
    s_worker_dispatch.switches.overflow=s_worker_dispatch.switches.overflow_us=0;
    s_worker_dispatch.switches.longest=(starter_script_switch_span_t){0};
#endif
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    if (compare_is_replay(s_frame_job.comparison_mode)) {
        if (!s_frame_result.skipped && admit_steady_vm()) {
            compare_replay_step();
            left_steady_vm();
        }
        s_worker_dispatch.end_core=esp_cpu_get_core_id();
        s_worker_dispatch.done=now_us(NULL);
        publish_steady_result();
        return;
    }
    if (s_compare_replay.language) script_engine_close(&s_compare_replay);
#endif
    if (!s_frame_result.skipped) {
        lua_app_input_t input=s_frame_job.input;
        input.names=s_frame_job.names;
        const bool sampled=starter_script_profile_begin();
        s_vm.engine.probe_cpu=sampled?starter_script_profile_us:NULL;
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
        if (sampled) starter_script_profile_trace_start();
#endif
        const unsigned detail=atomic_load(&s_frame_detail);
        const bool sparse_due=detail==SCRIPT_DETAIL_SPARSE &&
            (sequence==1 || sequence-s_last_frame_detail>=SCRIPT_COST_DETAIL_SPACING);
        s_worker_dispatch.near_detail=sampled && sparse_due && previous_near && sequence!=1;
        const bool sections=sampled && (detail==SCRIPT_DETAIL_ALL ||
            (sparse_due && (sequence%32==1 || s_worker_dispatch.near_detail)));
        if (sections) s_last_frame_detail=sequence;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
        if (s_frame_job.checkpoint_job) step_checkpoint_worker(&input,sampled);
        else
#endif
        {
        s_vm.engine.enter_vm=admit_steady_vm;
        s_vm.engine.leave_vm=left_steady_vm;
        s_frame_result.result=script_engine_worker_step(&s_vm.engine,&input,s_frame_job.words,
            &s_prepared_frame,s_frame_job.deadline,sections,&s_frame_result.timing);
        s_vm.engine.enter_vm=NULL;
        s_vm.engine.leave_vm=NULL;
        }
        s_frame_result.skipped=s_frame_result.timing.expiry==SCRIPT_EXPIRY_BEFORE_CALL;
        if (sampled) {
            s_worker_dispatch.clock=starter_script_profile_report();
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
            if (s_frame_result.result!=LUA_APP_OK || s_frame_result.timing.wall_us>=80000)
                s_worker_dispatch.switches=starter_script_profile_trace_snapshot();
#endif
            starter_script_profile_end();
        }
    }
    s_worker_dispatch.end_core=esp_cpu_get_core_id();
    s_worker_dispatch.done=now_us(NULL);
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    compare_empty_probe();
#endif
    publish_steady_result();
}

static lua_app_result_t prepare_first_frame(void)
{
    lua_app_input_t input=s_startup_input.input;
    input.names=s_startup_input.names;
    const bool sampled=starter_script_profile_begin();
    s_vm.engine.probe_cpu=sampled?starter_script_profile_us:NULL;
    lua_app_result_t result=script_engine_prepare_frame(&s_vm.engine,&input,s_startup_input.words,
                                                        &s_prepared_frame,!s_load_retry,&s_prepared_timing);
    if (sampled) starter_script_profile_end();
    return result;
}

#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
#include "starter_script_checkpoint_startup.inc"
#endif

#include "starter_script_compiled.inc"

static script_compiled_key_t s_load_key;
static bool s_load_compiled;

static uint32_t s_cold_reopen_generation[SCRIPT_ROUTES];

static bool allow_cold_reopen(lua_app_result_t result)
{
    const uint32_t generation=s_startup_input.package;
    if (result!=LUA_APP_CPU_TIME || s_load_program.engine!=SCRIPT_HOST_LUA ||
        s_load_program.builtin_bytecode || s_last_load.rom_source_reused ||
        s_last_load.phase!=SCRIPT_LOAD_COMPILE || !generation ||
        s_cold_reopen_generation[s_route]==generation) return false;
    /* The rejected VM has never published. The next explicit page entry may
     * try once; reopening again after a second miss remains quarantined
     * for this boot. No retry occurs within the current entry deadline. */
    s_cold_reopen_generation[s_route]=generation;
    return true;
}

static lua_app_result_t open_startup_app(void)
{
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
    starter_script_profile_trace_prime();
#endif
    lua_app_package_t program=s_load_program;
    const bool packed_match=match_packed_aquarium_rom(&program);
    if (packed_match) select_rom_program(&program);
    const bool cold=program.engine==SCRIPT_HOST_LUA && !program.builtin_bytecode;
    lua_compiled_output_t output={0};
    s_vm.engine.compile_cpu_us=cold?SCRIPT_SOURCE_COLD_CPU_US:0;
    s_vm.engine.compiled_output=NULL;
    s_vm.engine.resolve_rom_source=cold?resolve_aquarium_rom:NULL;
    if (cold) {
        output=begin_compiled();
        s_vm.engine.compiled_output=&output;
    }
    const lua_app_result_t result=open_app(&s_vm,&program);
    if (packed_match) s_vm.engine.load.rom_source_reused=true;
    s_vm.engine.compiled_output=NULL;
    s_vm.engine.resolve_rom_source=NULL;
    if (result==LUA_APP_OK && output.size)
        publish_compiled(s_load_key,output.size);
    return result;
}

#include "starter_script_trial.inc"

#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static void publish_checkpoint_scene_startup(unsigned free_before,unsigned largest,unsigned caps)
{
    const lua_app_result_t result=s_load_result;
    const uint32_t entry=s_startup_input.entry;
    s_load_done=now_us(NULL);
    s_last_load=s_vm.engine.load;
    publish_startup();
    /* A diagnostic can wait on the console or heap lock. The UI must be
     * able to consume READY while either is busy. */
    ESP_LOGI(TAG,"script-scene-admission result=%s plan-bytes=%zu internal-before=%u largest-before=%u internal-after=%zu entry=%" PRIu32,
        lua_app_result_name(result),sizeof(s_checkpoint_plan),free_before,largest,heap_caps_get_free_size(caps),entry);
}
#endif

static void script_loader(void *unused)
{
    (void)unused;
    const unsigned caps=MALLOC_CAP_8BIT|MALLOC_CAP_INTERNAL;
    for (;;) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        (void)service_package_trial();
        const unsigned stage=atomic_load(&s_loader);
        if (stage==SCRIPT_LOADER_CANCELED) {
            close_worker_vm();
            continue;
        }
        if (stage==SCRIPT_FRAME_QUEUED) {
            prepare_steady_frame();
            continue;
        }
        if (stage!=SCRIPT_LOADER_QUEUED) continue;
        /* Retry creates a clean interpreter on its owning task. */
        close_app(&s_vm);
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
#ifndef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        script_engine_close(&s_checkpoint_renderer);
        s_checkpoint_renderer=(script_engine_t){0};
#endif
        s_checkpoint_startup.count=0;
        s_vm.engine.checkpoint_role=LUA_APP_CHECKPOINT_LEGACY;
#endif
        unsigned start_core=esp_cpu_get_core_id();
        uint64_t start=now_us(NULL);
        s_load_wait_us=start-s_load_queued;
        unsigned free_before=heap_caps_get_free_size(caps);
        unsigned largest=heap_caps_get_largest_free_block(caps);
        size_t min_before=heap_caps_get_minimum_free_size(caps);
        s_vm.engine.load=(script_load_stats_t){0};
        s_vm.engine.is_canceled=loader_canceled;
        s_vm.engine.deadline_us=s_load_queued+startup_wait_us();
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        if (s_checkpoint_entry)
            s_vm.engine.deadline_us=scene_startup_worker_deadline(s_load_queued,start,startup_wait_us());
#endif
        if (start>=s_vm.engine.deadline_us) s_load_result=LUA_APP_EXPIRED;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
        else if (s_route==SCRIPT_COMPANION && free_before>=12288U && largest>=4096U &&
                 is_checkpoint_source(&s_load_program)) {
            lua_app_input_t input=s_startup_input.input;
            input.names=s_startup_input.names;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
            s_load_result=prepare_checkpoint_scene(&s_vm.engine,&s_load_program,
                &input,s_startup_input.words,&s_checkpoint_proposal,&s_prepared_frame,
                s_vm.engine.deadline_us,loader_canceled,&s_checkpoint_startup);
            publish_checkpoint_scene_startup(free_before,largest,caps);
#else
            s_load_result=prepare_checkpoint_pair(&s_vm.engine,&s_checkpoint_renderer,&s_load_program,
                &input,s_startup_input.words,&s_checkpoint_proposal,&s_prepared_frame,
                s_vm.engine.deadline_us,loader_canceled,&s_checkpoint_startup);
            s_load_done=now_us(NULL);
            s_last_load=s_vm.engine.load;
            publish_startup();
#endif
            continue;
        }
#endif
        else s_load_result=(free_before>=12288U && largest>=4096U)
            ? open_startup_app():LUA_APP_MEMORY;
        s_load_done=now_us(NULL);
        s_last_load=s_vm.engine.load;
        const lua_app_result_t opened=s_load_result;
        if (opened==LUA_APP_OK) s_load_result=prepare_first_frame();
        ESP_LOGI(TAG,"script-load engine=%u result=%s queue-us=%" PRIu64
                 " unpack-us=%" PRIu64 " vm-us=%" PRIu64 " compile-us=%" PRIu64
                 " top-us=%" PRIu64 " wall-us=%" PRIu64 " peak=%zu"
                 " internal-before=%u largest-before=%u internal-after=%zu boot-min-before=%zu boot-min-after=%zu",
                 s_load_program.engine,lua_app_result_name(opened),s_load_wait_us,
                 s_last_load.us[SCRIPT_LOAD_UNPACK],s_last_load.us[SCRIPT_LOAD_VM],
                 s_last_load.us[SCRIPT_LOAD_COMPILE],s_last_load.us[SCRIPT_LOAD_TOP],
                 s_load_done-start,s_last_load.peak,free_before,largest,
                 heap_caps_get_free_size(caps),min_before,heap_caps_get_minimum_free_size(caps));
        ESP_LOGI(TAG,"script-load-profile builtin=%u cached=%u cpu-unpack-us=%" PRIu64
                 " cpu-vm-us=%" PRIu64 " cpu-compile-us=%" PRIu64 " cpu-top-us=%" PRIu64
                 " start-core=%u end-core=%u cpu-mhz=%d priority=%u templates=%u rom-source-match=%u",
                 s_load_program.builtin_bytecode,s_load_compiled,s_last_load.cpu_us[SCRIPT_LOAD_UNPACK],
                 s_last_load.cpu_us[SCRIPT_LOAD_VM],s_last_load.cpu_us[SCRIPT_LOAD_COMPILE],
                 s_last_load.cpu_us[SCRIPT_LOAD_TOP],start_core,esp_cpu_get_core_id(),
                 esp_clk_cpu_freq()/1000000,(unsigned)uxTaskPriorityGet(NULL),s_last_load.templates,s_last_load.rom_source_reused);
        if (opened==LUA_APP_OK)
            ESP_LOGI(TAG,"script-first-prepare result=%s vm-wall-us=%" PRIu64
                     " vm-cpu-valid=%u vm-cpu-us=%" PRIu64 " entry=%" PRIu32 " quota-us=%u templates=%u",
                     lua_app_result_name(s_load_result),s_prepared_timing.wall_us,s_prepared_timing.has_cpu,
                     s_prepared_timing.cpu_us,s_startup_input.entry,s_prepared_timing.quota_us,s_prepared_timing.templates);
        s_load_done=now_us(NULL);
        publish_startup();
    }
}
#endif

static bool flush_script_saves(void)
{
    bool clean=true;
    for (unsigned route=0;route<SCRIPT_ROUTES;++route) {
        script_save_t request;
        if (xQueueReceive(s_save_queue[route],&request,0)!=pdTRUE) continue;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        char key[9];
        save_key(key,request.id);
#else
        const char *key=state_keys[route];
#endif
        esp_err_t status=store(key,&request,sizeof(request));
        if (status==ESP_OK) {
            ESP_LOGI(TAG,"saved %.6s value=%" PRId32,request.id,request.words[0]);
        } else {
            ESP_LOGE(TAG,"checkpoint failed %.6s: %s",request.id,esp_err_to_name(status));
            /* A newer checkpoint, if present, owns this slot. A different
             * application cannot start until these outstanding saves drain. */
            (void)xQueueSendToFront(s_save_queue[route],&request,0);
            clean=false;
        }
    }
    return clean;
}

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static bool service_script_saves(void)
{
    script_save_reply_t reply={0};
    const bool reading=xQueueReceive(s_save_reads,&reply.request,0)==pdTRUE;
    const bool clean=flush_script_saves();
    if (reading && now_us(NULL)<reply.request.deadline) {
        /* Take the read request before draining writes. Detach queues the
         * latest checkpoint before publishing the next application's read. */
        reply.status=clean?load_app_save(&reply.save,reply.request.id):ESP_ERR_INVALID_STATE;
        if (now_us(NULL)<reply.request.deadline) xQueueOverwrite(s_save_replies,&reply);
    }
    return clean;
}
#endif

static void save_task(void *unused)
{
    (void)unused;
    TickType_t wait=portMAX_DELAY;
    for (;;) {
        ulTaskNotifyTake(pdTRUE,wait);
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        const bool clean=service_script_saves();
        script_quarantine_t rejection;
        if (xQueueReceive(s_quarantine_queue,&rejection,0)==pdTRUE) {
            esp_err_t result=store("quarantine2",&rejection,sizeof(rejection));
            ESP_LOGI(TAG,"script-quarantine generation=%" PRIu32 " status=%s",
                     rejection.generation,esp_err_to_name(result));
        }
#else
        const bool clean=flush_script_saves();
#endif
        wait=clean?portMAX_DELAY:pdMS_TO_TICKS(1000);
    }
}

esp_err_t starter_script_init(starter_script_save_seed_t seed_save)
{
    if (s_ready) return ESP_OK;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (!esp_task_stack_is_sane_cache_disabled() ||
        !esp_ptr_internal(&s_upload) || !esp_ptr_internal(&s_quarantine))
        return ESP_ERR_INVALID_STATE;
    s_seed_save=seed_save;
#else
    (void)seed_save;
#endif
    nvs_handle_t handle;
    if (nvs_open(SCRIPT_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        /* A legacy generation-only marker belongs to build.237. Leave it
         * intact for firmware rollback and use only scoped records here. */
        size_t size=sizeof(s_quarantine);
        if (nvs_get_blob(handle,"quarantine2",&s_quarantine,&size)!=ESP_OK ||
            size!=sizeof(s_quarantine)) s_quarantine=(script_quarantine_t){0};
#endif
        for (unsigned route = 0; route < SCRIPT_ROUTES; ++route) {
            load_cached_package(handle, route);
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
            size_t size = sizeof(s_saved[route]);
            if (nvs_get_blob(handle, state_keys[route], &s_saved[route], &size) != ESP_OK ||
                size != sizeof(s_saved[route])) s_saved[route] = (script_save_t){0};
#endif
        }
        nvs_close(handle);
    }
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    s_save_owner=SCRIPT_ROUTES;
    s_active_rom_entry=is_rom_package(&s_cached[SCRIPT_COMPANION]);
    if (!s_cached[SCRIPT_COMPANION].generation) {
        /* Keep the SHA inputs and output in internal RAM; only the cached
         * copy is allowed to live in PSRAM. */
        s_active_rom_entry=load_default_package(&s_upload) && !quarantined(&s_upload);
        if (s_active_rom_entry) s_cached[SCRIPT_COMPANION]=s_upload;
        if (s_max_generation[SCRIPT_COMPANION]<1) s_max_generation[SCRIPT_COMPANION]=1;
    }
    /* Prime the selected package's save on the internal boot stack, including
     * when the bundled checkpoint replaces an older installed app in RAM. */
    app_package_t resident;
    if (s_cached[SCRIPT_COMPANION].generation &&
        parse(&resident,s_cached[SCRIPT_COMPANION].bytes,s_cached[SCRIPT_COMPANION].size))
        prime_startup_save(resident.id);
#endif
    for (unsigned route = 0; route < SCRIPT_ROUTES; ++route) {
        if (!s_save_queue[route]) s_save_queue[route] = xQueueCreate(1, sizeof(script_save_t));
        if (!s_save_queue[route]) return ESP_ERR_NO_MEM;
    }
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (!s_quarantine_queue) s_quarantine_queue=xQueueCreate(1,sizeof(script_quarantine_t));
    if (!s_quarantine_queue) return ESP_ERR_NO_MEM;
    /* Mailbox operations stay outside the Flash calls. Keep their storage
     * out of the contiguous internal heap used by the realtime connection. */
    const UBaseType_t mail_caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    if (!s_save_reads) s_save_reads=xQueueCreateWithCaps(1,sizeof(script_save_request_t),mail_caps);
    if (!s_save_replies) s_save_replies=xQueueCreateWithCaps(1,sizeof(script_save_reply_t),mail_caps);
    if (!s_save_reads || !s_save_replies) return ESP_ERR_NO_MEM;
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
    /* Single unpinned Lua logic lane: FreeRTOS places it on Core 1 while idle
     * (Voicute on Core 0) and on Core 0 during active TiRTC calls (Voicute paused,
     * audio on Core 1), with zero extra TCB or stack overhead. */
    if (!s_loader_task && xTaskCreateWithCaps(script_loader,"script_load",SCRIPT_STACK_BYTES,
            NULL,tskIDLE_PRIORITY+1,&s_loader_task,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS)
        return ESP_ERR_NO_MEM;
#elif defined(XIAOTAI_SCRIPT_LUA_ONLY)
    /* Keep the Lua worker below media priority and off the LVGL core. */
    if (!s_loader_task && xTaskCreatePinnedToCoreWithCaps(script_loader,"script_load",SCRIPT_STACK_BYTES,
            NULL,tskIDLE_PRIORITY+1,&s_loader_task,1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS)
        return ESP_ERR_NO_MEM;
#else
    if (!s_loader_task && xTaskCreateWithCaps(script_loader,"script_load",SCRIPT_STACK_BYTES,NULL,
                             tskIDLE_PRIORITY+1,&s_loader_task,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS)
        return ESP_ERR_NO_MEM;
#endif
#endif
    /* IDF's standard task allocator uses an internal stack. The Flash
     * functions independently verify the executing stack before every I/O. */
    if (!s_save_task && xTaskCreate(save_task,"script_save",3072,NULL,2,&s_save_task)!=pdPASS)
        return ESP_ERR_NO_MEM;
    s_ready = true;
    return ESP_OK;
}

static bool package_available(starter_script_route_t route)
{
    return s_ready &&
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
           !s_installing[route] &&
#endif
           s_cached[route].generation &&
           s_cached[route].generation != s_rejected_generation[route] &&
           (route != SCRIPT_COMPANION || s_companion_enabled);
}

bool starter_script_available(starter_script_route_t route)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    unsigned expected=SCRIPT_PACKAGE_IDLE;
    /* Only the serialized UI calls this function after initialization. */
    if (!atomic_compare_exchange_strong(&s_package_owner,&expected,SCRIPT_PACKAGE_DISPLAY))
        return expected==SCRIPT_PACKAGE_DISPLAY && package_available(route);
    const bool available=package_available(route);
    atomic_store(&s_package_owner,SCRIPT_PACKAGE_IDLE);
    return available;
#else
#ifdef CONFIG_STARTER_LUA_APP
    if (atomic_load(&s_lua_trial)) return false;
#endif
    return package_available(route);
#endif
}

static void checkpoint(uint64_t now, bool leaving)
{
    script_save_t *saved = &s_saved[s_route];
    const int32_t zeros[XAP_SAVE_WORDS] = {0};
    const void *previous = memcmp(saved->id, s_program.id, XAP_ID_SIZE) ? zeros : saved->words;
    if ((!leaving && now < s_next_save_us[s_route]) ||
        !memcmp(previous, s_words, sizeof(saved->words))) return;
    s_next_save_us[s_route] = now + SCRIPT_SAVE_US;
    memcpy(saved->id, s_program.id, XAP_ID_SIZE);
    memcpy(saved->words, s_words, sizeof(saved->words));
    xQueueOverwrite(s_save_queue[s_route], saved);
    xTaskNotifyGive(s_save_task);
}

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
void starter_script_suspend(bool paused)
{
    if (!s_canvas || s_script_paused==paused) return;
    s_script_paused=paused;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (s_checkpoint_entry && !s_loading) {
        s_checkpoint_first_sequence=s_frame_sequence+1;
        if (!s_checkpoint_first_sequence) ++s_checkpoint_first_sequence;
        starter_runtime_aquarium_script_mount(s_script_entry,s_cached[s_route].generation,
            paused?0:s_checkpoint_first_sequence);
    }
#endif
    if (paused) {
        if (s_loading) {
            starter_script_detach();
            return;
        }
        s_pointer=(script_host_pointer_t){0};
        s_touch_queue=(script_host_input_queue_t){0};
        s_input.intent=LUA_APP_NO_ACTION;
        s_input.consent=0;
        s_pause_pending=true;
    }
}
#endif

void starter_script_detach(void)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (!s_canvas) return;
    atomic_store(&s_exit_requested,s_has_frame && !s_script_fault);
    unsigned stage=atomic_load(&s_loader);
    while (stage!=SCRIPT_LOADER_IDLE && stage!=SCRIPT_LOADER_CANCELED &&
           !atomic_compare_exchange_weak(&s_loader,&stage,SCRIPT_LOADER_CANCELED)) {}
    if (stage!=SCRIPT_LOADER_IDLE) xTaskNotifyGive(s_loader_task);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    if (s_loading && s_checkpoint_entry) lv_obj_invalidate(s_canvas);
#endif
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (s_checkpoint_entry)
        starter_runtime_aquarium_script_mount(s_script_entry,s_cached[s_route].generation,0);
#endif
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    compare_finish("detach");
#endif
    if (s_has_frame) checkpoint(now_us(NULL),true);
    s_loading=false;
    s_script_task=NULL;
#else
    if (s_canvas) checkpoint(now_us(NULL),true);
#ifdef CONFIG_STARTER_LUA_APP
    close_app(&s_vm);
#endif
#endif
    s_canvas = NULL;
    s_channel = NULL;
    s_has_frame = false;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    atomic_store(&s_package_owner,SCRIPT_PACKAGE_IDLE);
#endif
}

void starter_script_companion_enabled(bool enabled)
{
    s_companion_enabled = enabled;
    if (!enabled && s_canvas && s_route == SCRIPT_COMPANION) {
        lv_obj_invalidate(s_canvas);
        starter_script_detach();
    }
}

bool starter_script_attach(starter_script_route_t route, lv_obj_t *canvas,
                           const starter_script_channel_t *channel)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    /* A detached worker still owns the singleton VM and mailbox until it
     * closes. Fail immediately instead of queuing a load behind an unknown wait. */
    if (atomic_load(&s_loader)==SCRIPT_LOADER_CANCELED) {
        ESP_LOGW(TAG,"script-attach-busy reason=worker-draining");
        return false;
    }
    const uint64_t attach_us=now_us(NULL);
    unsigned expected=SCRIPT_PACKAGE_IDLE;
    if (!atomic_compare_exchange_strong(&s_package_owner,&expected,SCRIPT_PACKAGE_DISPLAY))
        return false;
    if (!package_available(route) ||
        !parse(&s_program,s_cached[route].bytes,s_cached[route].size)) {
        atomic_store(&s_package_owner,SCRIPT_PACKAGE_IDLE);
        return false;
    }
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    if (route==SCRIPT_COMPANION && !is_checkpoint_source(&s_program)) {
        ESP_LOGW(TAG,"script-aquarium-rejected reason=package-identity revision=%u",s_program.revision);
        atomic_store(&s_package_owner,SCRIPT_PACKAGE_IDLE);
        return false;
    }
#endif
#else
    if (!starter_script_available(route) ||
        !parse(&s_program, s_cached[route].bytes, s_cached[route].size)) return false;
#endif
#if defined(CONFIG_STARTER_LUA_APP) && !defined(CONFIG_STARTER_DUAL_SCRIPT_APP)
    lua_app_result_t result=open_app(&s_vm,&s_program);
    if (result!=LUA_APP_OK) {
        s_rejected_generation[route]=s_cached[route].generation;
        ESP_LOGW(TAG,"open-rejected %.6s reason=%s",s_program.id,lua_app_result_name(result));
        return false;
    }
#endif
    s_canvas = canvas;
    s_route = route;
    s_channel = channel;
#ifdef CONFIG_STARTER_LUA_APP
    memset(s_words, 0, sizeof(s_words));
#else
    s_state = (xap_state_t){0};
#endif
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    s_next_save_us[route]=0;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    s_checkpoint_entry=route==SCRIPT_COMPANION && is_checkpoint_source(&s_program);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    if (route==SCRIPT_COMPANION && !s_checkpoint_entry)
        ESP_LOGI(TAG,"script-scene-unavailable reason=package-identity route=legacy revision=%u",s_program.revision);
    s_checkpoint_recovery=(script_checkpoint_recovery_t){0};
#endif
    s_checkpoint_input=(script_checkpoint_pending_t){0};
    s_checkpoint_first_sequence=1;
#endif
#else
    if (!memcmp(s_program.id,s_saved[route].id,XAP_ID_SIZE))
        memcpy(s_words,s_saved[route].words,sizeof(s_saved[route].words));
#endif
    s_frames[0].count = s_frames[1].count = 0;
    s_has_frame = false;
    s_wall_streak = s_wall_drops = s_max_attempt_us = 0;
    s_input = (app_input_t){.x=-1,.y=-1,.remote=-1};
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    s_pointer=(script_host_pointer_t){0};
    s_touch_queue=(script_host_input_queue_t){0};
    s_input.lifecycle=SCRIPT_START;
    ++s_script_entry;
    s_startup_retried=false;
    s_script_task=xTaskGetCurrentTaskHandle();
    s_script_fault=s_script_paused=s_pause_pending=s_touch_overflow=false;
    s_frame_sequence=0;
    s_worker_pressure=0;
    memset(s_input_tail,0,sizeof(s_input_tail));
    s_last_consent=(lua_app_request_t){0};
    s_loading=true;
    memset(&s_frame_profile,0,sizeof(s_frame_profile));
    s_visual_deferred_last=false;
#endif
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    const bool rom=route==SCRIPT_COMPANION && s_active_rom_entry && s_program.engine==SCRIPT_HOST_LUA;
    lua_app_package_t cached_program=s_program;
    const bool prepared=atomic_load(&s_loader)==SCRIPT_LOADER_IDLE &&
        atomic_load(&s_trial_state)==SCRIPT_TRIAL_IDLE &&
        select_compiled(&cached_program,route,&s_cached[route]);
    s_startup_limit_us=(rom || prepared)?SCRIPT_LOAD_WAIT_US:
        s_program.engine==SCRIPT_HOST_LUA?SCRIPT_SOURCE_COLD_WAIT_US:550000U;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    if (s_checkpoint_entry)
        s_startup_limit_us=scene_startup_wait_us(
            scene_startup_call_state(starter_runtime_status_snapshot().state));
#else
    if (s_checkpoint_entry) s_startup_limit_us=SCRIPT_LOAD_WAIT_US;
#endif
#endif
    s_started_us=attach_us;
#else
    s_started_us=now_us(NULL);
#endif
    s_last_step_us = s_next_send_us = s_steps = s_max_step_us = 0;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    request_startup_save();
    (void)starter_script_step();
    if (s_loading) arm_script_handoff();
    return true;
#else
    ESP_LOGI(TAG, "opened %.6s slot=%u generation=%" PRIu32 " value=%" PRId32,
             s_program.id, s_slot[route], s_cached[route].generation, s_words[0]);
    return starter_script_step();
#endif
}

static lv_area_t shape_area(const app_shape_t *shape, const lv_area_t *canvas)
{
    return (lv_area_t){canvas->x1 + shape->x, canvas->y1 + shape->y,
                       canvas->x1 + shape->x + shape->w - 1,
                       canvas->y1 + shape->y + shape->h - 1};
}

static bool same_shape(const app_shape_t *a, const app_shape_t *b)
{
    return a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h &&
           a->color == b->color && a->rounded == b->rounded;
}

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
bool starter_script_waiting(void)
{
    return s_loading;
}

#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
bool starter_script_waiting_for_scene(void)
{
    return s_loading && s_checkpoint_entry && s_route==SCRIPT_COMPANION;
}
#endif

static void sample_startup_input(script_startup_input_t *sample)
{
    memset(sample,0,sizeof(*sample));
    const starter_runtime_status_t runtime=starter_runtime_status_snapshot();
    sample->entry=s_script_entry;
    sample->package=s_cached[s_route].generation;
    sample->session=runtime.session_generation;
    sample->runtime_state=runtime.state;
    sample->touch=s_startup_touch_epoch;
    memcpy(sample->words,s_words,sizeof(sample->words));

    app_input_t *input=&sample->input;
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
    if (s_checkpoint_entry) input->scene_seed=scene2d_device_seed();
#endif
    input->x=input->y=input->remote=-1;
    input->lifecycle=SCRIPT_START;
    input->online=s_channel && s_channel->receive(s_program.id,&input->remote);
    input->has_remote=input->online && input->remote!=-1;
    input->authorized=s_channel && s_channel->control && s_channel->session;
    lv_disp_t *display=lv_obj_get_disp(s_canvas);
    input->width=lv_obj_get_width(s_canvas);
    input->height=lv_obj_get_height(s_canvas);
    if (!input->width || !input->height) {
        input->width=LUA_APP_WIDTH;
        input->height=LUA_APP_HEIGHT;
    }
    input->rotation=lv_disp_get_rotation(display);
    input->physical_width=lv_disp_get_physical_hor_res(display);
    input->physical_height=lv_disp_get_physical_ver_res(display);
    input->layout_epoch=1;
    input->platform_event=SCRIPT_EVENT_LAYOUT;
    if (input->authorized) s_channel->session(input);
    if (input->names && input->contacts) {
        if (input->contacts>8) input->contacts=8;
        memcpy(sample->names,input->names,input->contacts*sizeof(sample->names[0]));
    }
    input->names=NULL; /* Only fixed, owned bytes cross the task boundary. */
}

static void submit_startup(const script_startup_input_t *sample)
{
    memcpy(&s_startup_input,sample,sizeof(s_startup_input));
    s_load_program=s_program;
    s_load_key=compiled_key(s_route,&s_cached[s_route]);
    s_load_compiled=false;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (!s_checkpoint_entry)
#endif
    {
    if (s_route==SCRIPT_COMPANION && s_active_rom_entry && s_program.engine==SCRIPT_HOST_LUA)
        select_rom_program(&s_load_program);
    else if (atomic_load(&s_trial_state)==SCRIPT_TRIAL_IDLE)
        s_load_compiled=select_compiled(&s_load_program,s_route,&s_cached[s_route]);
    }
    s_load_queued=s_started_us;
    s_load_submit_us=now_us(NULL);
    s_load_retry=s_startup_retried;
    atomic_store(&s_exit_requested,false);
    atomic_store(&s_loader,SCRIPT_LOADER_QUEUED);
    xTaskNotifyGive(s_loader_task);
}

#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static bool retry_connected_scene_startup(uint64_t now, bool late)
{
    if (!s_checkpoint_entry || s_startup_retried) return false;
    script_startup_input_t current;
    sample_startup_input(&current);
    if (current.entry != s_startup_input.entry || current.package != s_startup_input.package)
        return false;
    const bool same_scope = current.session == s_startup_input.session &&
                            current.runtime_state == s_startup_input.runtime_state;
    const bool call_changed = scene_startup_call_scope_changed(
        s_startup_input.runtime_state, s_startup_input.session, current.runtime_state, current.session);
    if ((!same_scope && !call_changed) ||
        !scene_startup_retry_allowed(call_changed || scene_startup_call_state(current.runtime_state),
                                     s_startup_retried, s_load_result, late || call_changed))
        return false;
    ESP_LOGI(TAG, "script-call-startup-retry entry=%" PRIu32 " age-us=%" PRIu64
             " state=%u->%u session=%" PRIu32 "->%" PRIu32 " result=%s",
             current.entry, now - s_started_us, s_startup_input.runtime_state, current.runtime_state,
             s_startup_input.session, current.session, lua_app_result_name(s_load_result));
    s_startup_retried = true;
    s_startup_limit_us = scene_startup_wait_us(scene_startup_call_state(current.runtime_state));
    s_started_us = now_us(NULL);
    submit_startup(&current);
    return true;
}
#endif

static bool finish_startup(void)
{
    const unsigned stage=atomic_load(&s_loader);
    const uint64_t observed=now_us(NULL);
    if (observed-s_started_us>=startup_wait_us()) {
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        if (stage == SCRIPT_LOADER_READY && retry_connected_scene_startup(observed, true))
            return false;
#endif
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
        const char *waiting_for = stage == SCRIPT_LOADER_IDLE ? "save" :
            stage == SCRIPT_LOADER_QUEUED ? "dispatch" :
            stage == SCRIPT_LOADER_READY ? "publication" : "worker";
        ESP_LOGW(TAG, "script-startup timeout entry=%" PRIu32 " waiting-for=%s stage=%u budget-us=%" PRIu64,
                 s_script_entry, waiting_for, stage, startup_wait_us());
#else
        ESP_LOGW(TAG,"script-load waited too long for renderer, keeping native stage=%u",stage);
#endif
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        if (s_checkpoint_entry && stage==SCRIPT_LOADER_READY && s_load_done>=s_started_us &&
            observed>=s_load_done) {
            const uint64_t submit_age=s_load_submit_us-s_started_us;
            ESP_LOGW(TAG,"script-scene-startup-timeout entry=%" PRIu32 " queue-us=%" PRIu64
                     " submit-age-us=%" PRIu64 " dispatch-us=%" PRIu64
                     " prepared-age-us=%" PRIu64 " ui-handoff-us=%" PRIu64 " age-us=%" PRIu64,
                     s_script_entry,s_load_wait_us,submit_age,s_load_wait_us-submit_age,s_load_done-s_started_us,
                     observed-s_load_done,observed-s_started_us);
            log_checkpoint_startup(s_script_entry);
        }
#endif
        starter_script_detach();
        return false;
    }
    if (stage!=SCRIPT_LOADER_IDLE && stage!=SCRIPT_LOADER_READY) return false;
    if (!startup_save_ready()) return false;
    script_startup_input_t current;
    sample_startup_input(&current);
    /* The native runtime already handled these keys during preparation. Drop
     * their script notifications, and invalidate a frame that overlapped one. */
    const bool native_key=current.input.authorized && starter_runtime_take_script_key()!=0;
    if (stage==SCRIPT_LOADER_IDLE) {
        submit_startup(&current);
        return false;
    }
    s_load_handoff_us=now_us(NULL)-s_load_done;
    if (current.entry!=s_startup_input.entry || current.package!=s_startup_input.package ||
        current.session!=s_startup_input.session || current.runtime_state!=s_startup_input.runtime_state) {
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        if (retry_connected_scene_startup(observed, false)) return false;
#endif
        ESP_LOGI(TAG,"script-first-discard reason=scope");
        starter_script_detach();
        return false;
    }
    if (s_load_result!=LUA_APP_OK) {
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        if (retry_connected_scene_startup(observed, false)) return false;
#endif
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
        if (s_checkpoint_entry) log_checkpoint_startup(s_script_entry);
#endif
        bool reopen=allow_cold_reopen(s_load_result);
#if defined(CONFIG_STARTER_AQUARIUM_LUA_ONLY) && defined(CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM)
        /* Each explicit reentry gets a fresh budget. Deterministic failures
         * still reject this generation, and the current entry still closes. */
        if (s_checkpoint_entry &&
            (s_load_result==LUA_APP_MEMORY || s_load_result==LUA_APP_TIME ||
             s_load_result==LUA_APP_CPU_TIME || s_load_result==LUA_APP_EXPIRED))
            reopen=true;
#endif
        if (!reopen) reject_package(s_route,s_load_result);
        ++s_failures;
        ESP_LOGW(TAG,"open-rejected %.6s reason=%s phase=%u ui-handoff-us=%" PRIu64 " reopen=%u",
                 s_program.id,lua_app_result_name(s_load_result),s_last_load.phase,s_load_handoff_us,reopen);
        starter_script_detach();
        return false;
    }
    if (native_key || memcmp(&current,&s_startup_input,sizeof(current))) {
        if (!s_startup_retried && now_us(NULL)-s_started_us<startup_wait_us()) {
            s_startup_retried=true;
            ESP_LOGI(TAG,"script-first-discard reason=input retry=1");
            submit_startup(&current);
        } else {
            ESP_LOGI(TAG,"script-first-discard reason=input retry=0");
            starter_script_detach();
        }
        return false;
    }

    const uint64_t now=now_us(NULL);
    if (now-s_started_us>=startup_wait_us()) {
        starter_script_detach();
        return false;
    }
    s_input=current.input;
    s_input.names=s_startup_input.names;
    s_input.lifecycle=SCRIPT_RESUME;
    s_input.platform_event=0;
    s_front^=1U;
    s_frames[s_front]=s_prepared_frame;
    memcpy(s_words,s_prepared_frame.state,sizeof(s_words));
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (s_checkpoint_entry) {
        s_checkpoint_scene=s_checkpoint_proposal;
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
        scene2d_seed_package_tracks(&s_checkpoint_scene);
#endif
        starter_runtime_aquarium_script_mount(s_script_entry,s_cached[s_route].generation,s_checkpoint_first_sequence);
    }
#endif
    s_has_frame=true;
    s_steps=1;
    s_loading=false;
    s_frame_profile.memory=s_worker_memory;
    s_frame_profile.peak=s_worker_peak;
    atomic_store(&s_loader,SCRIPT_LOADER_ACTIVE);
    s_started_us=s_last_step_us=now;
    /* First publication only exposes geometry and in-memory state. A regular
     * committed tick or exit can checkpoint from here as usual. */
    const uint64_t draw_start=now_us(NULL);
    lv_obj_invalidate(s_canvas);
    const uint64_t draw_done=now_us(NULL);
    ESP_LOGI(TAG,"opened %.6s slot=%u generation=%" PRIu32
             " value=%" PRId32 " ui-handoff-us=%" PRIu64,
             s_program.id,s_slot[s_route],s_cached[s_route].generation,s_words[0],s_load_handoff_us);
    ESP_LOGI(TAG,"script-first-published entry=%" PRIu32 " wait-us=%" PRIu64
             " draw-submit-us=%" PRIu64 " ui-commit-us=%" PRIu64,
             s_script_entry,draw_done-s_load_queued,draw_done-draw_start,draw_done-now);
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (s_checkpoint_entry) {
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        const uint64_t submit_age=s_load_submit_us-s_load_queued;
        ESP_LOGI(TAG,"script-scene-startup-handoff entry=%" PRIu32 " submit-age-us=%" PRIu64
                 " dispatch-us=%" PRIu64 " prepared-age-us=%" PRIu64 " ui-handoff-us=%" PRIu64,
                 s_script_entry,submit_age,s_load_wait_us-submit_age,s_load_done-s_load_queued,s_load_handoff_us);
#endif
        log_checkpoint_startup(s_script_entry);
    }
#endif
    return true;
}

static void sample_complete_frame(uint64_t started)
{
    uint32_t elapsed=now_us(NULL)-started;
    if (elapsed>s_frame_profile.frame_max_us) s_frame_profile.frame_max_us=elapsed;
}
#endif

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
#include "starter_script_steady.inc"
#else
bool starter_script_step(void)
{
    if (!s_canvas) return false;
    uint64_t now = now_us(NULL);
    if (s_last_step_us && now - s_last_step_us < SCRIPT_MIN_UPDATE_US) return true;
    s_last_step_us = now;
    app_frame_t *old = &s_frames[s_front], *next = &s_frames[s_front ^ 1U];
#ifdef CONFIG_STARTER_LUA_APP
    s_input.ms = (int32_t)(((now - s_started_us) / 1000U) % INT32_MAX);
    s_input.remote = -1;
    s_input.online = s_channel && s_channel->receive(s_program.id, &s_input.remote);
    s_input.has_remote = s_input.online && s_input.remote != -1;
    s_input.guest = false;
    s_input.generation = 0;
    s_input.authorized = s_channel && s_channel->control && s_channel->session;
    if (s_input.authorized) s_channel->session(&s_input);
    s_input.can_send = s_input.online && now >= s_next_send_us;
    lua_app_result_t result=step_app(&s_vm,&s_input,s_words,next);
    uint32_t wall = now_us(NULL) - now;
    if (wall > s_max_attempt_us) s_max_attempt_us = wall;
    if (result != LUA_APP_OK) {
        s_rejected_generation[s_route] = s_cached[s_route].generation;
        ++s_failures;
        ESP_LOGW(TAG, "stopped %.6s reason=%s peak-bytes=%zu wall-us=%" PRIu32,
                 s_program.id, lua_app_result_name(result), app_peak(&s_vm), wall);
        lv_obj_invalidate(s_canvas);
        starter_script_detach();
        return false;
    }
    if (wall > s_max_step_us) s_max_step_us = wall;
    memcpy(s_words, next->state, sizeof(s_words));
    s_input.intent = LUA_APP_NO_ACTION;
    s_input.consent = 0;
    s_input.receipt = next->request.ticket;
    s_input.receipt_status = next->request.ticket && s_input.authorized
        ? s_channel->control(&next->request) : 0;
#else
    s_input.tick = ((now - s_started_us) / (SCRIPT_PERIOD_MS * 1000U)) % INT32_MAX;
    s_input.remote = -1;
    s_input.connected = s_channel && s_channel->receive(s_program.id, &s_input.remote);
    // TiRTC requires the existing FreeRTOS ABI on this target. No per-task
    // CPU clock is available here. The 1500 us deadline measures elapsed wall time.
    xap_step_stats_t stats;
    xap_step_result_t result = xap_step_diagnosed(&s_program, &s_state, &s_input, next,
                                                now_us, NULL, NULL, &stats);
    if (!record_step_result(result, &stats)) {
        s_rejected_generation[s_route] = s_cached[s_route].generation;
        lv_obj_invalidate(s_canvas);
        starter_script_detach();
        return false;
    }
    if (result != XAP_STEP_OK) return true;
    if (stats.wall_us > s_max_step_us) s_max_step_us = (uint32_t)stats.wall_us;
#endif
    s_has_frame = true;
    ++s_steps;
    s_input.x = s_input.y = -1;
    if (next->send && s_channel && now >= s_next_send_us) {
        s_next_send_us = now + SCRIPT_SEND_US;
        s_channel->send(s_program.id, next->message);
    }
    checkpoint(now, false);
    lv_area_t canvas;
    lv_obj_get_coords(s_canvas, &canvas);
    size_t count = old->count > next->count ? old->count : next->count;
    for (size_t i = 0; i < count; ++i) {
        if (i < old->count && i < next->count && same_shape(&old->scene[i], &next->scene[i])) continue;
        if (i < old->count) {
            lv_area_t area = shape_area(&old->scene[i], &canvas);
            lv_obj_invalidate_area(s_canvas, &area);
        }
        if (i < next->count) {
            lv_area_t area = shape_area(&next->scene[i], &canvas);
            lv_obj_invalidate_area(s_canvas, &area);
        }
    }
    s_front ^= 1U;
    return true;
}

#endif

bool starter_script_draw(lv_event_t *event)
{
    if (!s_has_frame || !s_canvas || lv_event_get_target(event) != s_canvas) return false;
    lv_draw_ctx_t *draw = lv_event_get_draw_ctx(event);
    lv_area_t canvas;
    lv_obj_get_coords(s_canvas, &canvas);
    lv_draw_rect_dsc_t style;
    lv_draw_rect_dsc_init(&style);
    style.bg_opa = LV_OPA_COVER;
    const app_frame_t *frame = &s_frames[s_front];
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    if (s_compare_preview_visible) frame=&s_compare_preview;
#endif
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
    if (s_checkpoint_entry && s_scene2d_fb.pixels && s_scene2d_fb.fb_frames > 0 &&
        draw->buf && draw->buf_area && draw->clip_area) {
        lv_area_t clip;
        if (_lv_area_intersect(&clip, draw->clip_area, &canvas)) {
            const int32_t buf_w = lv_area_get_width(draw->buf_area);
            const int32_t copy_w = lv_area_get_width(&clip);
            uint16_t *dst_base = (uint16_t *)draw->buf;
            for (int32_t y = clip.y1; y <= clip.y2; ++y) {
                const int32_t sy = y - canvas.y1;
                const int32_t sx = clip.x1 - canvas.x1;
                if (sy < 0 || sy >= s_scene2d_fb.height || sx < 0 || sx + copy_w > s_scene2d_fb.width)
                    continue;
                uint16_t *dst = dst_base + (y - draw->buf_area->y1) * buf_w + (clip.x1 - draw->buf_area->x1);
                const uint16_t *src = s_scene2d_fb.pixels + sy * s_scene2d_fb.width + sx;
                memcpy(dst, src, (size_t)copy_w * sizeof(uint16_t));
            }
        }
    } else
#endif
    for (size_t i = 0; i < frame->count; ++i) {
        const app_shape_t *shape = &frame->scene[i];
        lv_area_t area = shape_area(shape, &canvas);
        // XAP uses solid fills without outlines or shadows. Skip off-clip
        // shapes without changing the rectangle (and its corner radius).
        if (!_lv_area_is_on(&area, draw->clip_area)) continue;
        style.bg_color = lv_color_hex(shape->color);
        style.radius = shape->rounded ? LV_RADIUS_CIRCLE : 0;
        lv_draw_rect(draw, &style, &area);
    }
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    lv_draw_label_dsc_t label;
    lv_draw_label_dsc_init(&label);
    label.font=lv_obj_get_style_text_font(s_canvas,LV_PART_MAIN);
    for (unsigned i=0;i<frame->text_count;++i) {
        const int x=canvas.x1+frame->texts[i].x,y=canvas.y1+frame->texts[i].y;
        lv_area_t area={x,y,canvas.x2,canvas.y2};
        label.color=lv_color_hex(frame->texts[i].color);
        lv_draw_label(draw,&label,&area,frame->texts[i].text,NULL);
    }
#endif
    return true;
}

bool starter_script_touch(lv_event_t *event)
{
    if (!s_canvas || lv_event_get_target(event) != s_canvas) return false;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (s_loading) return false;
#endif
    lv_indev_t *pointer = lv_indev_get_act();
    if (!pointer || lv_indev_get_type(pointer) != LV_INDEV_TYPE_POINTER) return true;
    lv_area_t canvas;
    lv_point_t point;
    lv_obj_get_coords(s_canvas, &canvas);
    lv_indev_get_point(pointer, &point);
    int x = point.x - canvas.x1, y = point.y - canvas.y1;
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (x >= 0 && x < XAP_WIDTH && y >= 0 && y < XAP_HEIGHT) {
        s_input.x = x;
        s_input.y = y;
    }
#else
    (void)x;
    (void)y;
#endif
    return true;
}

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
void starter_script_pointer(lv_event_t *event)
{
    if (!s_canvas || s_script_paused || lv_event_get_target(event)!=s_canvas) return;
    lv_event_code_t code=lv_event_get_code(event);
    unsigned gesture=SCRIPT_TOUCH_NONE;
    if (code==LV_EVENT_PRESSED) gesture=SCRIPT_TOUCH_DOWN;
    else if (code==LV_EVENT_PRESSING) gesture=SCRIPT_TOUCH_MOVE;
    else if (code==LV_EVENT_RELEASED) gesture=SCRIPT_TOUCH_UP;
    else if (code==LV_EVENT_PRESS_LOST) gesture=SCRIPT_TOUCH_CANCEL;
    if (!gesture) return;
    if (s_loading) {
        if (gesture!=SCRIPT_TOUCH_MOVE) ++s_startup_touch_epoch;
        return;
    }
    lv_indev_t *pointer=lv_indev_get_act();
    if (!pointer || lv_indev_get_type(pointer)!=LV_INDEV_TYPE_POINTER) return;
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    if (compare_replay_requested()) compare_finish("touch");
#endif
    lv_point_t point;
    lv_area_t area;
    lv_indev_get_point(pointer,&point);
    lv_obj_get_coords(s_canvas,&area);
    int x=point.x-area.x1,y=point.y-area.y1;
    bool inside=script_host_hit(x,y,0,0,lv_obj_get_width(s_canvas),lv_obj_get_height(s_canvas));
    unsigned result=script_host_pointer(&s_pointer,gesture,1,x,y,inside?1:0);
    const script_host_touch_t touch={gesture,1,x,y,result!=0};
    /* Keep substantive queued clicks when pointer motion floods the queue. */
    if (s_touch_queue.count==sizeof(s_touch_queue.items)/sizeof(s_touch_queue.items[0])) {
        script_host_touch_t pending[8];
        unsigned count=0;
        bool removed=false;
        while (s_touch_queue.count) {
            script_host_touch_t item;
            script_host_take_touch(&s_touch_queue,&item);
            if (!removed && !item.click) removed=true;
            else pending[count++]=item;
        }
        for (unsigned i=0;i<count;++i) script_host_push_touch(&s_touch_queue,pending[i]);
        if (!removed) {
            if (touch.click) s_touch_overflow=true;
            return;
        }
    }
    (void)script_host_push_touch(&s_touch_queue,touch);
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
    if (s_checkpoint_entry && touch.click && inside) {
        const uint32_t now_ms=(uint32_t)(((now_us(NULL)-s_started_us)/1000U)%INT32_MAX);
        scene2d_on_touch(&s_scene2d,(int16_t)x,(int16_t)y,now_ms);
    }
#endif
}
#endif

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
starter_script_observation_t starter_script_observe(void)
{
    starter_script_observation_t sample={
        .active=s_has_frame,.loading=s_loading,.route=s_route,
        .steps=s_steps,.failures=s_failures,.vm_max_us=s_max_step_us,
        .max_attempt_us=s_max_attempt_us,.wall_drops=s_wall_drops,.wall_streak=s_wall_streak,
        .cpu_samples=s_frame_profile.samples,.cpu_missing=s_frame_profile.missing,
        .visual_deferrals=s_frame_profile.visual_deferrals,
        .cpu_max_us=s_frame_profile.cpu_max_us,.draw_max_us=s_frame_profile.draw_max_us,
        .frame_max_us=s_frame_profile.frame_max_us,.state0=s_words[0],.state1=s_words[1],
        .queue_max_us=s_frame_profile.queue_max_us,.ready_max_us=s_frame_profile.ready_max_us,
        .receive_max_us=s_frame_profile.receive_max_us,.publish_max_us=s_frame_profile.publish_max_us,
        .above_target=s_frame_profile.above_target,.detail_frames=s_frame_profile.detail_frames,
        .binding_max_us=s_frame_profile.binding_max_us,.gc_max_us=s_frame_profile.gc_max_us,
        .template_max_us=s_frame_profile.template_max_us,.template_builds=s_frame_profile.template_builds,
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
        .checkpoint_samples=s_frame_profile.checkpoint_samples,.checkpoint_missing=s_frame_profile.checkpoint_missing,
        .checkpoint_pressure_frames=s_frame_profile.checkpoint_pressure_frames,
        .checkpoint_cpu_max_us=s_frame_profile.checkpoint_cpu_max_us,
        .checkpoint_wall_max_us=s_frame_profile.checkpoint_wall_max_us,
#endif
    };
    if (s_canvas) {
        memcpy(sample.id,s_program.id,XAP_ID_SIZE);
        sample.engine=s_program.engine;
        sample.slot=s_slot[s_route];
        sample.generation=s_cached[s_route].generation;
        sample.memory=s_frame_profile.memory;
        sample.peak=s_frame_profile.peak;
    }
    return sample;
}

void starter_script_print_observation(const starter_script_observation_t *sample)
{
    printf("script active=%u id=%.6s route=%u slot=%u steps=%" PRIu32
           " vm-max-us=%" PRIu32 " failures=%" PRIu32 " state0=%" PRId32
           " vm-bss=%zu loading=%u app-gen=%" PRIu32 " state1=%" PRId32 "\n",
           sample->active,sample->id,sample->route,sample->slot,sample->steps,
           sample->vm_max_us,sample->failures,sample->state0,
           sizeof(s_cached)+sizeof(s_upload)+sizeof(s_words)+sizeof(s_frames),
           sample->loading,sample->generation,sample->state1);
    printf("script-vm engine=%u memory-bytes=%zu peak-bytes=%zu cap-bytes=%u max-wall-us=%" PRIu32 "\n",
           sample->engine,sample->memory,sample->peak,LUA_APP_MEMORY_MAX,sample->max_attempt_us);
    printf("script-budget wall-drops=%" PRIu32 " wall-streak=%" PRIu32 " wall-miss-limit=%u"
           " vm-wall-attempt-max-us=%" PRIu32 "\n",
           sample->wall_drops,sample->wall_streak,SCRIPT_WALL_MISS_LIMIT,sample->max_attempt_us);
    printf("script-frame cpu-samples=%" PRIu32 " cpu-missing=%" PRIu32
           " vm-cpu-max-us=%" PRIu32 " draw-submit-max-us=%" PRIu32 " frame-max-us=%" PRIu32
           " hold-limit=%u\n",sample->cpu_samples,sample->cpu_missing,
           sample->cpu_max_us,sample->draw_max_us,sample->frame_max_us,SCRIPT_FRAME_HOLD_LIMIT);
    printf("script-visual deferred=%" PRIu32 "\n",sample->visual_deferrals);
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    printf("script-checkpoint-pressure cpu-samples=%" PRIu32 " cpu-missing=%" PRIu32
           " cpu-max-us=%" PRIu32 " wall-max-us=%" PRIu32 " at-pressure=%" PRIu32 " pressure-us=%u\n",
           sample->checkpoint_samples,sample->checkpoint_missing,sample->checkpoint_cpu_max_us,
           sample->checkpoint_wall_max_us,sample->checkpoint_pressure_frames,SCRIPT_PRESSURE_CPU_US);
#endif
    printf("script-worker queue-max-us=%" PRIu32 " publish-max-us=%" PRIu32
           " ready-max-us=%" PRIu32 " receive-max-us=%" PRIu32
           " above-3ms=%" PRIu32 " detail=%" PRIu32 " binding-max-us=%" PRIu32
           " gc-max-us=%" PRIu32 " template-max-us=%" PRIu32 " templates=%" PRIu32
           " hard-cpu-us=%u publish-limit-us=%u\n",sample->queue_max_us,sample->publish_max_us,
           sample->ready_max_us,sample->receive_max_us,sample->above_target,sample->detail_frames,sample->binding_max_us,sample->gc_max_us,
           sample->template_max_us,sample->template_builds,SCRIPT_WORK_CPU_US,SCRIPT_PUBLISH_US);
}
#else
void starter_script_status(void)
{
    printf("script active=%u id=%.6s route=%u slot=%u steps=%" PRIu32
           " vm-max-us=%" PRIu32 " failures=%" PRIu32 " state0=%" PRId32
           " vm-bss=%zu\n", s_has_frame, s_canvas ? s_program.id : "",
           s_route, s_slot[s_route], s_steps, s_max_step_us, s_failures, s_words[0],
           sizeof(s_cached) + sizeof(s_upload) + sizeof(s_words) + sizeof(s_frames));
#ifdef CONFIG_STARTER_LUA_APP
    printf("script-vm engine=%u memory-bytes=%zu peak-bytes=%zu cap-bytes=%u max-wall-us=%" PRIu32 "\n",
           s_program.engine,app_used(&s_vm),app_peak(&s_vm),LUA_APP_MEMORY_MAX,s_max_attempt_us);
#endif
    printf("script-budget wall-drops=%" PRIu32 " wall-streak=%" PRIu32 " wall-miss-limit=%u"
           " vm-wall-attempt-max-us=%" PRIu32 "\n",
           s_wall_drops, s_wall_streak, SCRIPT_WALL_MISS_LIMIT, s_max_attempt_us);
}
#endif

static bool decode_hex(const char *text, uint8_t *bytes, size_t size)
{
    const char *digits = "0123456789abcdef";
    if (!text || !bytes || strlen(text) != 2 * size) return false;
    for (size_t i = 0; i < size; ++i) {
        const char *high = strchr(digits, text[2 * i]);
        const char *low = strchr(digits, text[2 * i + 1]);
        if (!high || !low) return false;
        bytes[i] = ((high - digits) << 4) | (low - digits);
    }
    return true;
}

esp_err_t starter_script_begin(starter_script_route_t route, const char *digest)
{
    if ((unsigned)route >= SCRIPT_ROUTES || !digest) return ESP_ERR_INVALID_ARG;
    if (!s_ready) return ESP_ERR_INVALID_STATE;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (atomic_load(&s_trial_state)!=SCRIPT_TRIAL_IDLE) return ESP_ERR_INVALID_STATE;
#endif
#ifdef CONFIG_STARTER_LUA_APP
    s_rollback_upload = false;
#endif
    s_upload = (script_record_t){0};
    s_upload_route = route;
    s_upload_open = decode_hex(digest, s_upload.digest, sizeof(s_upload.digest));
    return s_upload_open ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t starter_script_append(const char *offset, const char *hex)
{
    if (!offset || !hex) return ESP_ERR_INVALID_ARG;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (atomic_load(&s_trial_state)!=SCRIPT_TRIAL_IDLE) return ESP_ERR_INVALID_STATE;
#endif
    size_t chars = strlen(hex);
    if (!s_upload_open || !offset[0] || strspn(offset, "0123456789") != strlen(offset) ||
        strtoul(offset, NULL, 10) != s_upload.size || !chars || chars % 2 || chars > 256 ||
        chars / 2 > sizeof(s_upload.bytes) - s_upload.size ||
        !decode_hex(hex, s_upload.bytes + s_upload.size, chars / 2)) {
        s_upload_open = false;
        return ESP_ERR_INVALID_ARG;
    }
    s_upload.size += chars / 2;
    return ESP_OK;
}

#ifdef XIAOTAI_SCRIPT_LUA_ONLY
static bool unsupported_upload(size_t bytes)
{
    return s_upload.size>SCRIPT_HOST_HEADER && s_upload.size<=APP_PACKAGE_MAX &&
        bytes==offsetof(script_record_t,bytes)+s_upload.size &&
        !memcmp(s_upload.bytes,"XSA1",4) && s_upload.bytes[4]==SCRIPT_HOST_PYTHON;
}
#endif

static esp_err_t install_package(void)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    const uint64_t deadline_us=now_us(NULL)+SCRIPT_TRIAL_WAIT_US;
#endif
    app_package_t program;
    size_t bytes = offsetof(script_record_t, bytes) + s_upload.size;
    bool pending = s_upload_open;
    s_upload_open = false;
    if (!pending) return ESP_ERR_INVALID_STATE;
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
    if (unsupported_upload(bytes)) return ESP_ERR_NOT_SUPPORTED;
#endif
    if (!verify(&s_upload, bytes, &program)) return ESP_ERR_INVALID_CRC;
#ifdef CONFIG_STARTER_LUA_APP
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    const bool rom=s_upload_route==SCRIPT_COMPANION && is_rom_package(&s_upload);
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    if (s_upload_route == SCRIPT_COMPANION && !is_checkpoint_source(&program))
        return ESP_ERR_NOT_SUPPORTED;
#else
    if (rom) select_rom_program(&program);
#endif
    const lua_app_result_t result=run_package_trial(&program,deadline_us);
    if (result!=LUA_APP_OK) {
        ESP_LOGW(TAG,"install-rejected %.6s reason=%s",program.id,lua_app_result_name(result));
        return result==LUA_APP_TIME || result==LUA_APP_CPU_TIME || result==LUA_APP_EXPIRED
            ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_ARG;
    }
#else
    if (!lvgl_port_lock(100)) return ESP_ERR_TIMEOUT;
    if (s_canvas) {
        lvgl_port_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_lua_trial,true);
    lvgl_port_unlock();
    active_app_t trial={0};
    lua_app_result_t result=open_app(&trial,&program);
    if (result==LUA_APP_OK) {
        app_frame_t frame;
        const int32_t words[LUA_APP_SAVE_WORDS]={0};
        const app_input_t in={.x=-1,.y=-1};
        result=step_app(&trial,&in,words,&frame);
    }
    close_app(&trial);
    atomic_store(&s_lua_trial,false);
    if (result != LUA_APP_OK) {
        ESP_LOGW(TAG, "install-rejected %.6s reason=%s peak-bytes=%zu",
                 program.id, lua_app_result_name(result), app_peak(&trial));
        return result==LUA_APP_TIME || result==LUA_APP_CPU_TIME || result==LUA_APP_EXPIRED
            ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_ARG;
    }
#endif
#else
    xap_state_t state = {0};
    xap_frame_t frame;
    xap_input_t input = {.x = -1, .y = -1, .remote = -1};
    xap_step_stats_t stats;
    xap_step_result_t result = xap_step_diagnosed(&program, &state, &input, &frame,
                                                now_us, NULL, NULL, &stats);
    if (result != XAP_STEP_OK) {
        log_step_budget("install-rejected", program.id, result, &stats);
        return result == XAP_STEP_WALL_BUDGET ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_ARG;
    }
#endif
    script_record_t *cache = &s_cached[s_upload_route];
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (now_us(NULL)>=deadline_us) return ESP_ERR_TIMEOUT;
    const uint32_t generation = s_max_generation[s_upload_route];
    if (generation==UINT32_MAX) return ESP_ERR_INVALID_STATE;
#else
    if (!lvgl_port_lock(1000)) return ESP_ERR_TIMEOUT;
    const uint32_t generation = cache->generation;
    if ((s_canvas && s_route == s_upload_route) || generation == UINT32_MAX) {
        lvgl_port_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    s_installing[s_upload_route] = true;
#endif
    s_upload.generation = generation + 1;
    unsigned slot = s_slot[s_upload_route] ^ 1U;
#ifdef CONFIG_STARTER_LUA_APP
    if (s_rollback_upload) slot = s_slot[s_upload_route];
    s_rollback_upload = false;
#endif
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
    lvgl_port_unlock();
#endif
    esp_err_t status = store(package_keys[s_upload_route][slot], &s_upload, bytes);
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    ESP_LOGI(TAG,"script-install-store status=%s repl-stack-min=%u",
             esp_err_to_name(status),(unsigned)uxTaskGetStackHighWaterMark(NULL));
#endif
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
    /* The selected route cannot attach while the console writes flash. */
    while (!lvgl_port_lock(1000)) vTaskDelay(1);
#endif
    if (status == ESP_OK) {
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        if (!rom && s_trial.compiled_size)
            publish_compiled(compiled_key(s_upload_route,&s_upload),s_trial.compiled_size);
#endif
        *cache = s_upload;
        s_slot[s_upload_route] = slot;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        s_max_generation[s_upload_route]=s_upload.generation;
        if (s_upload_route==SCRIPT_COMPANION) s_active_rom_entry=rom;
#endif
    }
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
    s_installing[s_upload_route] = false;
    lvgl_port_unlock();
#endif
    return status;
}

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static bool reserve_package_writer(void)
{
    if (!esp_task_stack_is_sane_cache_disabled() || !esp_ptr_internal(&s_upload)) return false;
    if (atomic_load(&s_trial_state)!=SCRIPT_TRIAL_IDLE) return false;
    unsigned expected=SCRIPT_PACKAGE_IDLE;
    if (!atomic_compare_exchange_strong(&s_package_owner,&expected,SCRIPT_PACKAGE_WRITER))
        return false;
    if (atomic_load(&s_loader)==SCRIPT_LOADER_IDLE) return true;
    atomic_store(&s_package_owner,SCRIPT_PACKAGE_IDLE);
    return false;
}
#endif

esp_err_t starter_script_install(void)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (!reserve_package_writer()) return ESP_ERR_INVALID_STATE;
    const esp_err_t status=install_package();
    atomic_store(&s_package_owner,SCRIPT_PACKAGE_IDLE);
    return status;
#else
    return install_package();
#endif
}


#ifdef CONFIG_STARTER_LUA_APP
bool starter_script_consent(lua_app_action_t action, uint32_t handle)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    /* The aquarium polls the same confirmed visit until it is consumed.
     * Once placed in a frame, never replay it via a fallback after cancellation. */
    if (action==LUA_APP_INVITE && handle && handle==s_dispatched_invite) return true;
    if (s_loading || s_script_paused) return false;
#endif
    if (!handle || !s_canvas || !s_program.rtc || !s_channel || !s_channel->control) return false;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (action!=LUA_APP_MUTE && action!=LUA_APP_UNMUTE &&
        s_last_consent.action==action && s_last_consent.handle==handle) return true;
    if (s_input.intent!=LUA_APP_NO_ACTION)
        return s_input.intent==action && s_input.consent==handle;
#else
    if (s_input.intent != LUA_APP_NO_ACTION) return true;
#endif
    s_input.intent = action;
    s_input.consent = handle;
    return true;
}

static esp_err_t rollback_package(starter_script_route_t route,bool force_rom)
{
    s_upload_open=false;
    if (!s_ready || !s_cached[route].generation) return ESP_ERR_INVALID_STATE;
    const script_record_t *current=&s_cached[route];
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (force_rom && is_rom_package(current)) return ESP_OK;
#endif
    nvs_handle_t handle;
    esp_err_t status=force_rom?ESP_ERR_NVS_NOT_FOUND:nvs_open(SCRIPT_NAMESPACE,NVS_READONLY,&handle);
    size_t size=sizeof(s_upload);
    if (status==ESP_OK) {
        status=nvs_get_blob(handle,package_keys[route][s_slot[route]^1U],&s_upload,&size);
        nvs_close(handle);
    }
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
    if (status==ESP_OK && unsupported_upload(size)) status=ESP_ERR_NVS_NOT_FOUND;
#endif
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (status==ESP_ERR_NVS_NOT_FOUND && route==SCRIPT_COMPANION && load_default_package(&s_upload)) {
        size=offsetof(script_record_t,bytes)+s_upload.size;
        status=ESP_OK;
    }
#endif
    if (status!=ESP_OK) return status;
    app_package_t program;
    if (!verify(&s_upload,size,&program) || !s_upload.generation || s_upload.generation>=current->generation
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        || quarantined(&s_upload)
#endif
    ) return ESP_ERR_INVALID_CRC;
    if (!memcmp(s_upload.digest,current->digest,sizeof(s_upload.digest))) return ESP_OK;
    s_upload_route=route;
    s_upload_open=true;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    /* A ROM recovery also preserves the previously installed user package. */
    s_rollback_upload=!is_rom_package(&s_upload);
#else
    s_rollback_upload=true;
#endif
    status=install_package();
    s_rollback_upload=false;
    return status;
}

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static esp_err_t rollback_with_writer(starter_script_route_t route,bool force_rom)
{
    s_upload_open=false;
    if (!reserve_package_writer()) return ESP_ERR_INVALID_STATE;
    const esp_err_t status=rollback_package(route,force_rom);
    atomic_store(&s_package_owner,SCRIPT_PACKAGE_IDLE);
    return status;
}

esp_err_t starter_script_rollback_rom(void)
{
    return rollback_with_writer(SCRIPT_COMPANION,true);
}

esp_err_t starter_script_set_frame_detail(const char *mode)
{
    unsigned detail;
    if (!strcmp(mode,"sparse")) detail=SCRIPT_DETAIL_SPARSE;
    else if (!strcmp(mode,"all")) detail=SCRIPT_DETAIL_ALL;
    else if (!strcmp(mode,"off")) detail=SCRIPT_DETAIL_OFF;
    else return ESP_ERR_INVALID_ARG;
    atomic_store(&s_frame_detail,detail);
    return ESP_OK;
}
#endif

esp_err_t starter_script_rollback(starter_script_route_t route)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    return rollback_with_writer(route,false);
#else
    return rollback_package(route,false);
#endif
}

#endif
