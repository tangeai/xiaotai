#ifndef XIAOTAI_LUA_APP_H
#define XIAOTAI_LUA_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    LUA_APP_API = 1, LUA_APP_ID = 6, LUA_APP_SOURCE_MAX = 8192, LUA_APP_COMPILED_MAX = 16 * 1024,
    LUA_APP_PACKAGE_MAX = 4096 + 20, LUA_APP_MEMORY_MAX = 64 * 1024,
    LUA_APP_WIDTH = 304, LUA_APP_HEIGHT = 192, LUA_APP_SHAPES = 64, LUA_APP_SAVE_WORDS = 4,
};

typedef struct {
    const char *source;
    size_t length;
    size_t expanded_length;
    char id[LUA_APP_ID];
    bool rtc;
    bool builtin_bytecode; /* Set only for a firmware-owned payload, never on package input. */
    uint8_t engine, entry, permissions;
    uint16_t revision;
} lua_app_package_t;

typedef enum {
    LUA_APP_NO_ACTION, LUA_APP_ACCEPT, LUA_APP_REJECT, LUA_APP_MUTE, LUA_APP_UNMUTE, LUA_APP_LEAVE,
    LUA_APP_INVITE, LUA_APP_CANCEL, LUA_APP_VIDEO_OFF, LUA_APP_VIDEO_ON,
    LUA_APP_TONE, LUA_APP_AI_START, LUA_APP_AI_STOP,
} lua_app_action_t;

typedef struct {
    lua_app_action_t action;
    uint32_t handle, ticket;
} lua_app_request_t;

typedef struct {
    int32_t ms, x, y, remote;
    uint32_t generation;
    bool online, has_remote, guest, can_send;
    bool mic, authorized, allow_visual_defer, observe_budget;
    unsigned phase;
    uint32_t invite, session, consent, receipt;
    lua_app_action_t intent;
    int receipt_status;
    unsigned contacts;
    const char (*names)[32];
    unsigned capabilities, width, height, physical_width, physical_height, rotation;
    unsigned layout_epoch, gesture, pointer, key, lifecycle;
    int32_t pointer_x, pointer_y, event_value;
    unsigned platform_event, ai_state, local_audio, peer_audio;
    uint32_t scene_seed;
    unsigned standard_call_role;
} lua_app_input_t;

typedef struct {
    int16_t x, y, w, h;
    uint32_t color;
    bool rounded;
} lua_app_shape_t;

typedef struct {
    lua_app_shape_t scene[LUA_APP_SHAPES];
    int32_t state[LUA_APP_SAVE_WORDS], message;
    unsigned count, pixels;
    bool send, visual_deferred;
    uint8_t recomputable_save;
    lua_app_request_t request;
    struct {
        int16_t x, y;
        uint32_t color;
        char text[33];
    } texts[8];
    unsigned text_count;
} lua_app_frame_t;

typedef enum {
    LUA_APP_OK, LUA_APP_INVALID, LUA_APP_ERROR, LUA_APP_MEMORY,
    LUA_APP_INSTRUCTIONS, LUA_APP_TIME, LUA_APP_DRAW_LIMIT, LUA_APP_CPU_TIME, LUA_APP_EXPIRED,
    LUA_APP_STARTUP_EFFECT,
} lua_app_result_t;

/* RAM-only, scoped by the caller to one package/entry/session. Persistence
 * continues to use the existing four save words. */
enum { LUA_APP_CHECKPOINT_VERSION=1, LUA_APP_CHECKPOINT_WORDS=64 };
typedef struct {
    uint32_t version;
    int32_t words[LUA_APP_CHECKPOINT_WORDS];
} lua_app_checkpoint_t;
typedef enum {
    LUA_APP_CHECKPOINT_LEGACY, LUA_APP_CHECKPOINT_BUSINESS, LUA_APP_CHECKPOINT_RENDER,
} lua_app_checkpoint_role_t;

typedef uint64_t (*lua_app_clock_t)(void *);
#define SCRIPT_CPU_UNAVAILABLE UINT64_MAX
typedef enum { SCRIPT_LOAD_VM, SCRIPT_LOAD_UNPACK, SCRIPT_LOAD_COMPILE, SCRIPT_LOAD_TOP, SCRIPT_LOAD_DUMP,
               SCRIPT_LOAD_PHASES } script_load_phase_t;
enum { SCRIPT_LOAD_TOP_US=12000, SCRIPT_LOAD_COMPILE_US=40000, SCRIPT_PACKAGE_COMPILE_US=100000,
       SCRIPT_LOAD_WAIT_US=300000, SCRIPT_STEP_US=3000, SCRIPT_FIRST_CPU_US=6000 };
enum { SCRIPT_CPU_BINDINGS, SCRIPT_CPU_GC, SCRIPT_CPU_TEMPLATES,
       SCRIPT_CPU_ALLOC, SCRIPT_CPU_VM, SCRIPT_CPU_DRAW, SCRIPT_CPU_GROUPS };
typedef struct {
    uint64_t us[SCRIPT_CPU_GROUPS], since[SCRIPT_CPU_GROUPS];
    unsigned samples[SCRIPT_CPU_GROUPS], calls[SCRIPT_CPU_GROUPS];
    unsigned depth[SCRIPT_CPU_GROUPS];
} script_cpu_sections_t;

typedef struct {
    char *bytes;
    size_t capacity, size;
} lua_compiled_output_t;

typedef enum { SCRIPT_REJECT_NONE, SCRIPT_REJECT_HOOK, SCRIPT_REJECT_RETURN } script_reject_at_t;
enum { SCRIPT_HOOK_SAMPLES=8, SCRIPT_BUDGET_NO_SAMPLE=UINT16_MAX };
typedef struct {
    uint16_t defer_cached_us, defer_measured_us, reject_us;
    uint16_t hook_us[SCRIPT_HOOK_SAMPLES];
    uint8_t hook_mask;
    bool defer_seen;
    script_reject_at_t reject_at;
} script_budget_observation_t;

typedef struct {
    uint64_t us[SCRIPT_LOAD_PHASES], started;
    uint64_t cpu_us[SCRIPT_LOAD_PHASES], cpu_started;
    uint64_t cpu_elapsed;
    uint64_t deadline_us;
    lua_app_clock_t probe_cpu;
    bool (*is_canceled)(void);
    bool (*enter_vm)(void);
    void (*leave_vm)(void);
    script_load_phase_t phase;
    unsigned step_cpu_us, step_wall_us, compile_cpu_us, templates, hook_checks, compile_allocations;
    unsigned wait_only_hooks;
    uint64_t hook_expired_us;
    script_reject_at_t reject_at;
    uint16_t reject_us;
    script_cpu_sections_t *sections;
    script_budget_observation_t *observation;
    lua_compiled_output_t *compiled_output;
    bool (*resolve_rom_source)(lua_app_package_t *expanded);
    size_t peak, compile_peak;
    bool cpu_missing, hook_expired, time_sections, rom_source_reused, vm_not_entered;
    lua_app_checkpoint_role_t checkpoint_role;
    unsigned total_cpu_limit;
    uint64_t total_cpu_start,total_wall_start;
} script_load_stats_t;

typedef struct {
    script_load_stats_t *stats;
    uint64_t started;
    unsigned group;
} script_cpu_section_t;

static inline script_cpu_section_t script_cpu_section(script_load_stats_t *stats,unsigned group)
{
    script_cpu_section_t section={stats,SCRIPT_CPU_UNAVAILABLE,group};
    if (!stats || !stats->sections) return section;
    script_cpu_sections_t *sections=stats->sections;
    ++sections->calls[group];
    if (!stats->time_sections || !stats->probe_cpu) return section;
    section.started=stats->probe_cpu(NULL);
    if (section.started==SCRIPT_CPU_UNAVAILABLE) return section;
    if (!sections->depth[group]++) sections->since[group]=section.started;
    ++sections->samples[group];
    return section;
}

static inline void script_cpu_section_end(script_cpu_section_t *section)
{
    if (section->started==SCRIPT_CPU_UNAVAILABLE) return;
    script_load_stats_t *stats=section->stats;
    script_cpu_sections_t *sections=stats->sections;
    const unsigned group=section->group;
    if (--sections->depth[group]) return;
    const uint64_t now=stats->probe_cpu(NULL);
    if (now!=SCRIPT_CPU_UNAVAILABLE && now>=sections->since[group])
        sections->us[group]+=now-sections->since[group];
}

static inline void script_cpu_finish(script_load_stats_t *stats,bool failed)
{
    if (!stats || !stats->sections || !stats->time_sections || !stats->probe_cpu) return;
    script_cpu_sections_t *sections=stats->sections;
    const uint64_t now=stats->probe_cpu(NULL);
    if (now==SCRIPT_CPU_UNAVAILABLE) return;
    if (failed && !stats->cpu_missing && now>=stats->cpu_started)
        stats->cpu_elapsed=now-stats->cpu_started;
    for (unsigned group=0;group<SCRIPT_CPU_GROUPS;++group) {
        if (sections->depth[group] && now>=sections->since[group])
            sections->us[group]+=now-sections->since[group];
        sections->depth[group]=0;
    }
}

/* Used only on adapters built with GCC or Clang. A failed VM call can
 * longjmp past the scope; detail samples describe completed binding calls. */
#define SCRIPT_CPU_SECTION(stats,group) \
    script_cpu_section_t profile __attribute__((cleanup(script_cpu_section_end))) = \
        script_cpu_section(stats,group)

static inline lua_app_result_t script_load_wait_check(const script_load_stats_t *stats,
                                                      uint64_t now, unsigned quota)
{
    if ((stats->deadline_us && now>=stats->deadline_us) ||
        (stats->is_canceled && stats->is_canceled())) return LUA_APP_EXPIRED;
    if (stats->probe_cpu && !stats->cpu_missing) return LUA_APP_OK;
    if (stats->total_cpu_limit && now-stats->total_wall_start>stats->total_cpu_limit)
        return LUA_APP_TIME;
    const unsigned wall_quota=stats->step_wall_us?stats->step_wall_us:quota;
    return now-stats->started>wall_quota?LUA_APP_TIME:LUA_APP_OK;
}

static inline lua_app_result_t script_load_budget(script_load_stats_t *stats,
                                                  uint64_t now, unsigned quota, uint64_t cpu)
{
    if (stats->probe_cpu) {
        if (cpu==SCRIPT_CPU_UNAVAILABLE || cpu<stats->cpu_started) stats->cpu_missing=true;
        if (!stats->cpu_missing) stats->cpu_elapsed=cpu-stats->cpu_started;
    }
    const lua_app_result_t wait=script_load_wait_check(stats,now,quota);
    if (wait!=LUA_APP_OK) return wait;
    if (stats->probe_cpu && !stats->cpu_missing)
        return stats->cpu_elapsed>quota ||
            (stats->total_cpu_limit && cpu-stats->total_cpu_start>stats->total_cpu_limit)
            ? LUA_APP_CPU_TIME:LUA_APP_OK;
    return LUA_APP_OK;
}

static inline lua_app_result_t script_load_check(script_load_stats_t *stats,
                                                 uint64_t now, unsigned quota)
{
    return script_load_budget(stats,now,quota,stats->probe_cpu?stats->probe_cpu(NULL):0);
}

static inline unsigned script_compile_quota(const script_load_stats_t *stats)
{
    return stats->compile_cpu_us?stats->compile_cpu_us:SCRIPT_LOAD_COMPILE_US;
}

static inline lua_app_result_t script_load_end(script_load_stats_t *stats, uint64_t now)
{
    const unsigned limit[]={20000,8000,script_compile_quota(stats),SCRIPT_LOAD_TOP_US,8000};
    uint64_t cpu=stats->probe_cpu?stats->probe_cpu(NULL):0;
    stats->us[stats->phase]=now-stats->started;
    lua_app_result_t result=script_load_budget(stats,now,limit[stats->phase],cpu);
    stats->cpu_us[stats->phase]=stats->cpu_missing?SCRIPT_CPU_UNAVAILABLE:stats->cpu_elapsed;
    return result;
}

static inline void script_load_begin(script_load_stats_t *stats,script_load_phase_t phase,uint64_t now)
{
    stats->phase=phase;
    stats->started=now;
    stats->cpu_elapsed=0;
    stats->cpu_started=stats->probe_cpu?stats->probe_cpu(NULL):SCRIPT_CPU_UNAVAILABLE;
    stats->cpu_missing=stats->probe_cpu && stats->cpu_started==SCRIPT_CPU_UNAVAILABLE;
}

typedef struct {
    void *vm;
    lua_app_clock_t clock;
    void *clock_context;
    const lua_app_input_t *input;
    lua_app_frame_t *output;
    size_t bytes, peak;
    script_load_stats_t *load;
    uint64_t started;
    unsigned checks;
    uint32_t ticket;
    bool rtc;
    uint8_t permissions;
    lua_app_result_t fault;
    lua_app_checkpoint_role_t checkpoint_role;
    const lua_app_checkpoint_t *checkpoint_input;
    lua_app_checkpoint_t *checkpoint_output;
} lua_app_t;

bool lua_app_package(lua_app_package_t *package, const uint8_t *data, size_t size);
lua_app_result_t lua_app_open(lua_app_t *app, const lua_app_package_t *package,
                              lua_app_clock_t clock, void *context);
lua_app_result_t lua_app_open_measured(lua_app_t *app,const lua_app_package_t *package,
                                      lua_app_clock_t clock,void *context,script_load_stats_t *stats);
lua_app_result_t lua_app_step(lua_app_t *app, const lua_app_input_t *input,
                              const int32_t saved[LUA_APP_SAVE_WORDS], lua_app_frame_t *frame);
lua_app_result_t lua_app_step_measured(lua_app_t *app, const lua_app_input_t *input,
                                      const int32_t saved[LUA_APP_SAVE_WORDS], lua_app_frame_t *frame,
                                      script_load_stats_t *budget);
lua_app_result_t lua_app_checkpoint_step_measured(lua_app_t *app,const lua_app_input_t *input,
    const int32_t saved[LUA_APP_SAVE_WORDS],const lua_app_checkpoint_t *committed,
    lua_app_checkpoint_t *proposal,lua_app_frame_t *frame,script_load_stats_t *budget);
void lua_app_close(lua_app_t *app);
const char *lua_app_result_name(lua_app_result_t result);
#endif
