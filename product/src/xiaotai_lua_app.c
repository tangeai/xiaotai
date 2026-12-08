#include "xiaotai_lua_app.h"
#include "lauxlib.h"
#include "lua.h"

#include <stdlib.h>
#include <string.h>

enum { HOOK_INTERVAL = 64, STEP_CHECKS = 64, STEP_US = 3000, LOAD_US = 40000 };

bool lua_app_package(lua_app_package_t *package, const uint8_t *data, size_t size)
{
    if (!package || !data || size <= 12 || size > LUA_APP_PACKAGE_MAX ||
        memcmp(data, "LUA1", 4) || data[10] != LUA_APP_API || data[11] ||
        memchr(data + 12, '\0', size - 12)) return false;
    for (unsigned i = 4; i < 10; ++i)
        if (!((data[i] >= 'a' && data[i] <= 'z') || (data[i] >= '0' && data[i] <= '9')))
            return false;
    *package = (lua_app_package_t){.source = (const char *)data + 12, .length = size - 12};
    memcpy(package->id, data + 4, LUA_APP_ID);
    return true;
}

static void *allocate(void *context, void *pointer, size_t old, size_t size)
{
    lua_app_t *app = context;
    if (!pointer) old = 0;
    if (!size) {
        free(pointer);
        app->bytes -= old;
        return NULL;
    }
    if (size > LUA_APP_MEMORY_MAX - app->bytes + old) return NULL;
    void *next = realloc(pointer, size);
    if (!next) return NULL;
    app->bytes = app->bytes - old + size;
    if (app->peak < app->bytes) app->peak = app->bytes;
    return next;
}

static lua_app_t *current(lua_State *vm)
{
    return *(lua_app_t **)lua_getextraspace(vm);
}

static int fail(lua_State *vm, lua_app_result_t fault)
{
    current(vm)->fault = fault;
    return luaL_error(vm, "%s", lua_app_result_name(fault));
}

static void check_budget(lua_State *vm, lua_Debug *debug)
{
    (void)debug;
    lua_app_t *app = current(vm);
    if (++app->checks > STEP_CHECKS) fail(vm, LUA_APP_INSTRUCTIONS);
    if (app->clock(app->clock_context) - app->started >
        (app->output ? STEP_US : LOAD_US)) fail(vm, LUA_APP_TIME);
}

static int integer(lua_State *vm, int arg, int min, int max)
{
    lua_Integer value = luaL_checkinteger(vm, arg);
    luaL_argcheck(vm, value >= min && value <= max, arg, "outside host API bounds");
    return (int)value;
}

static void emit(lua_State *vm, lua_app_shape_t rect)
{
    lua_app_frame_t *frame = current(vm)->output;
    if (rect.x >= LUA_APP_WIDTH || rect.y >= LUA_APP_HEIGHT) return;
    if (rect.w > LUA_APP_WIDTH - rect.x) rect.w = LUA_APP_WIDTH - rect.x;
    if (rect.h > LUA_APP_HEIGHT - rect.y) rect.h = LUA_APP_HEIGHT - rect.y;
    unsigned pixels = (unsigned)rect.w * rect.h;
    if (frame->count == LUA_APP_SHAPES ||
        pixels > 2U * LUA_APP_WIDTH * LUA_APP_HEIGHT - frame->pixels)
        (void)fail(vm, LUA_APP_DRAW_LIMIT);
    frame->scene[frame->count++] = rect;
    frame->pixels += pixels;
}

static int shape(lua_State *vm)
{
    if (!current(vm)->output) return luaL_error(vm, "draw outside frame");
    lua_app_shape_t rect = {
        .x = integer(vm, 1, 0, LUA_APP_WIDTH - 1), .y = integer(vm, 2, 0, LUA_APP_HEIGHT - 1),
        .w = integer(vm, 3, 1, LUA_APP_WIDTH), .h = integer(vm, 4, 1, LUA_APP_HEIGHT),
        .color = integer(vm, 5, 0, 0xffffff), .rounded = lua_toboolean(vm, 6),
    };
    emit(vm, rect);
    return 0;
}

static int sprite(lua_State *vm)
{
    if (!current(vm)->output) return luaL_error(vm, "draw outside frame");
    int x = integer(vm, 1, 0, LUA_APP_WIDTH - 1), y = integer(vm, 2, 0, LUA_APP_HEIGHT - 1);
    int width = integer(vm, 3, 1, 16), height = integer(vm, 4, 1, 16);
    int scale = integer(vm, 5, 1, 4), color = integer(vm, 6, 0, 0xffffff);
    size_t length;
    const char *mask = luaL_checklstring(vm, 7, &length);
    luaL_argcheck(vm, length == (size_t)(width * height), 7, "invalid sprite length");
    for (int row = 0; row < height; ++row) {
        for (int column = 0; column < width;) {
            int first = column;
            char pixel = mask[row * width + column++];
            if (pixel == '.') continue;
            luaL_argcheck(vm, pixel == '#', 7, "invalid sprite pixel");
            while (column < width && mask[row * width + column] == '#') ++column;
            emit(vm, (lua_app_shape_t){
                .x=x + first * scale, .y=y + row * scale, .w=(column - first) * scale,
                .h=scale, .color=(uint32_t)color
            });
        }
    }
    return 0;
}

static int input(lua_State *vm)
{
    const lua_app_input_t *in = current(vm)->input;
    if (!in) return luaL_error(vm, "input outside frame");
    lua_pushinteger(vm, in->ms);
    lua_pushinteger(vm, in->x);
    lua_pushinteger(vm, in->y);
    lua_pushboolean(vm, in->online);
    if (in->has_remote) lua_pushinteger(vm, in->remote);
    else lua_pushnil(vm);
    return 5;
}

static int storage(lua_State *vm)
{
    lua_app_frame_t *frame = current(vm)->output;
    if (!frame) return luaL_error(vm, "storage outside frame");
    int slot = integer(vm, 1, 1, LUA_APP_SAVE_WORDS) - 1;
    if (lua_gettop(vm) >= 2) frame->state[slot] = integer(vm, 2, INT32_MIN, INT32_MAX);
    lua_pushinteger(vm, frame->state[slot]);
    return 1;
}

static int send(lua_State *vm)
{
    lua_app_t *app = current(vm);
    if (!app->output) return luaL_error(vm, "message outside frame");
    int32_t value = integer(vm, 1, INT32_MIN, INT32_MAX);
    if (app->input->online) {
        app->output->message = value;
        app->output->send = true;
    }
    return 0;
}

static int bootstrap(lua_State *vm)
{
    const lua_app_package_t *package = lua_touserdata(vm, 1);
    static const luaL_Reg methods[] = {
        {"rect", shape}, {"sprite", sprite}, {"input", input}, {"store", storage}, {"send", send}, {NULL, NULL}
    };
    luaL_newlib(vm, methods);
    lua_pushinteger(vm, LUA_APP_API);
    lua_setfield(vm, -2, "version");
    lua_setglobal(vm, "host");
    int status = luaL_loadbufferx(vm, package->source, package->length, "=app", "t");
    if (status != LUA_OK) {
        current(vm)->fault = status == LUA_ERRMEM ? LUA_APP_MEMORY : LUA_APP_INVALID;
        return lua_error(vm);
    }
    check_budget(vm, NULL);
    lua_call(vm, 0, 1);
    if (!lua_isfunction(vm, -1)) return fail(vm, LUA_APP_INVALID);
    return 1;
}

static lua_app_result_t result(lua_app_t *app, int rc, unsigned limit)
{
    if (app->fault) return app->fault;
    if (rc == LUA_ERRMEM) return LUA_APP_MEMORY;
    if (rc != LUA_OK) return LUA_APP_ERROR;
    return app->clock(app->clock_context) - app->started > limit ? LUA_APP_TIME : LUA_APP_OK;
}

lua_app_result_t lua_app_open(lua_app_t *app, const lua_app_package_t *package,
                              lua_app_clock_t clock, void *context)
{
    if (!app || app->vm || !package || !package->source ||
        !package->length || package->length > LUA_APP_SOURCE_MAX || !clock) return LUA_APP_INVALID;
    *app = (lua_app_t){.clock = clock, .clock_context = context, .started = clock(context)};
    lua_State *vm = lua_newstate(allocate, app);
    if (!vm) return LUA_APP_MEMORY;
    app->vm = vm;
    *(lua_app_t **)lua_getextraspace(vm) = app;
    lua_sethook(vm, check_budget, LUA_MASKCOUNT, HOOK_INTERVAL);
    lua_pushcfunction(vm, bootstrap);
    lua_pushlightuserdata(vm, (void *)package);
    lua_app_result_t status = result(app, lua_pcall(vm, 1, 1, 0), LOAD_US);
    if (status != LUA_APP_OK) lua_app_close(app);
    return status;
}

lua_app_result_t lua_app_step(lua_app_t *app, const lua_app_input_t *in,
                              const int32_t saved[LUA_APP_SAVE_WORDS], lua_app_frame_t *frame)
{
    if (!app || !app->vm || !in || !saved || !frame || app->fault) return LUA_APP_INVALID;
    lua_State *vm = app->vm;
    *frame = (lua_app_frame_t){0};
    memcpy(frame->state, saved, sizeof(frame->state));
    app->input = in;
    app->output = frame;
    app->started = app->clock(app->clock_context);
    app->checks = 0;
    lua_pushvalue(vm, 1);
    lua_app_result_t status = result(app, lua_pcall(vm, 0, 0, 0), STEP_US);
    app->output = NULL;
    app->input = NULL;
    if (status != LUA_APP_OK) {
        *frame = (lua_app_frame_t){0};
        lua_app_close(app);
    }
    return status;
}

void lua_app_close(lua_app_t *app)
{
    if (app->vm) lua_close(app->vm);
    app->vm = NULL;
}

const char *lua_app_result_name(lua_app_result_t result)
{
    static const char *const names[] = {
        "ok", "invalid-source", "lua-error", "lua-memory", "instructions", "wall-time", "draw-limit"
    };
    return names[result];
}
