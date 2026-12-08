#ifndef XIAOTAI_LUA_APP_H
#define XIAOTAI_LUA_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    LUA_APP_API = 1, LUA_APP_ID = 6, LUA_APP_SOURCE_MAX = 8192,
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
    bool mic, authorized;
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
    bool send;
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
    LUA_APP_INSTRUCTIONS, LUA_APP_TIME, LUA_APP_DRAW_LIMIT,
} lua_app_result_t;

typedef uint64_t (*lua_app_clock_t)(void *);
typedef enum { SCRIPT_LOAD_VM, SCRIPT_LOAD_UNPACK, SCRIPT_LOAD_COMPILE, SCRIPT_LOAD_TOP,
               SCRIPT_LOAD_PHASES } script_load_phase_t;
enum { SCRIPT_LOAD_TOP_US=12000, SCRIPT_LOAD_COMPILE_US=40000 };
typedef struct {
    uint64_t us[SCRIPT_LOAD_PHASES], started;
    uint64_t cpu_us[SCRIPT_LOAD_PHASES], cpu_started;
    lua_app_clock_t probe_cpu;
    bool (*is_canceled)(void);
    script_load_phase_t phase;
    size_t peak;
} script_load_stats_t;

static inline bool script_load_end(script_load_stats_t *stats, uint64_t now)
{
    const unsigned limit[]={20000,8000,SCRIPT_LOAD_COMPILE_US,SCRIPT_LOAD_TOP_US};
    stats->us[stats->phase]=now-stats->started;
    if (stats->probe_cpu) stats->cpu_us[stats->phase]=stats->probe_cpu(NULL)-stats->cpu_started;
    return stats->us[stats->phase]<=limit[stats->phase] &&
           (!stats->is_canceled || !stats->is_canceled());
}

static inline void script_load_begin(script_load_stats_t *stats,script_load_phase_t phase,uint64_t now)
{
    stats->phase=phase;
    stats->started=now;
    if (stats->probe_cpu) stats->cpu_started=stats->probe_cpu(NULL);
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
} lua_app_t;

bool lua_app_package(lua_app_package_t *package, const uint8_t *data, size_t size);
lua_app_result_t lua_app_open(lua_app_t *app, const lua_app_package_t *package,
                              lua_app_clock_t clock, void *context);
lua_app_result_t lua_app_open_measured(lua_app_t *app,const lua_app_package_t *package,
                                      lua_app_clock_t clock,void *context,script_load_stats_t *stats);
lua_app_result_t lua_app_step(lua_app_t *app, const lua_app_input_t *input,
                              const int32_t saved[LUA_APP_SAVE_WORDS], lua_app_frame_t *frame);
void lua_app_close(lua_app_t *app);
const char *lua_app_result_name(lua_app_result_t result);
#endif
