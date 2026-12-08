#include "xiaotai_lua_app.h"
#include "lauxlib.h"
#include "lua.h"

#include <stdlib.h>
#include <string.h>

enum { HOOK_INTERVAL = 64, STEP_CHECKS = 64, STEP_US = 3000, LOAD_US = 40000 };

bool lua_app_package(lua_app_package_t *package, const uint8_t *data, size_t size)
{
    if (!package || !data || size <= 12 || size > LUA_APP_PACKAGE_MAX ||
        memcmp(data, "LUA1", 4) || data[10] != LUA_APP_API || data[11] > 3) return false;
    for (unsigned i = 4; i < 10; ++i)
        if (!((data[i] >= 'a' && data[i] <= 'z') || (data[i] >= '0' && data[i] <= '9')))
            return false;
    *package = (lua_app_package_t){.source = (const char *)data + 12, .length = size - 12};
    package->rtc = (data[11] & 2U) != 0;
    if (data[11] & 1U) {
        if (size <= 14) return false;
        package->expanded_length = (size_t)data[12] | (size_t)data[13] << 8;
        if (!package->expanded_length || package->expanded_length > LUA_APP_SOURCE_MAX)
            return false;
        package->source += 2;
        package->length -= 2;
    } else if (memchr(package->source, '\0', package->length)) return false;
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
    lua_pushboolean(vm, in->online && current(vm)->rtc);
    if (in->has_remote && current(vm)->rtc) lua_pushinteger(vm, in->remote);
    else lua_pushnil(vm);
    lua_pushinteger(vm, current(vm)->rtc ? in->generation : 0);
    lua_pushboolean(vm, current(vm)->rtc && in->guest);
    lua_pushboolean(vm, current(vm)->rtc && in->can_send);
    return 8;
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
    if (app->rtc && app->input->online) {
        app->output->message = value;
        app->output->send = true;
    }
    return 0;
}

static int session(lua_State *vm)
{
    const lua_app_t *app = current(vm);
    const lua_app_input_t *in = app->input;
    if (!in || !app->rtc || !in->authorized) return 0;
    lua_pushinteger(vm, in->phase);
    lua_pushinteger(vm, in->invite);
    lua_pushinteger(vm, in->session);
    lua_pushboolean(vm, in->mic);
    lua_pushinteger(vm, in->intent);
    lua_pushinteger(vm, in->consent);
    lua_pushinteger(vm, in->receipt);
    lua_pushinteger(vm, in->receipt_status);
    return 8;
}

static int request(lua_State *vm, lua_app_action_t action)
{
    lua_app_t *app = current(vm);
    const lua_app_input_t *in = app->input;
    lua_Integer handle = luaL_checkinteger(vm, 1);
    if (!in || !app->rtc || !in->authorized) {
        lua_pushinteger(vm, -1);
        return 1;
    }
    bool approval = action == LUA_APP_ACCEPT || action == LUA_APP_REJECT;
    if (handle <= 0 || (uint64_t)handle > UINT32_MAX || handle != in->consent ||
        action != in->intent || handle != (approval ? in->invite : in->session)) {
        lua_pushinteger(vm, -2);
        return 1;
    }
    if (app->output->request.ticket) {
        lua_pushinteger(vm, -3);
        return 1;
    }
    if (!++app->ticket) ++app->ticket;
    app->output->request = (lua_app_request_t){.action=action,.handle=handle,.ticket=app->ticket};
    lua_pushinteger(vm, app->ticket);
    return 1;
}

static int respond(lua_State *vm)
{
    luaL_checktype(vm, 2, LUA_TBOOLEAN);
    return request(vm, lua_toboolean(vm, 2) ? LUA_APP_ACCEPT : LUA_APP_REJECT);
}

static int microphone(lua_State *vm)
{
    luaL_checktype(vm, 2, LUA_TBOOLEAN);
    return request(vm, lua_toboolean(vm, 2) ? LUA_APP_UNMUTE : LUA_APP_MUTE);
}

static int leave(lua_State *vm)
{
    return request(vm, LUA_APP_LEAVE);
}

static int contacts(lua_State *vm)
{
    const lua_app_t *app = current(vm);
    const lua_app_input_t *in = app->input;
    if (!in || !app->rtc || !in->authorized || !in->names) return 0;
    if (!lua_gettop(vm)) {
        lua_pushinteger(vm, in->contacts);
        return 1;
    }
    unsigned index = integer(vm, 1, 1, 8) - 1U;
    if (index >= in->contacts) return 0;
    lua_pushstring(vm, in->names[index]);
    return 1;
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
    static const luaL_Reg rtc[] = {
        {"state", session}, {"respond", respond}, {"leave", leave}, {"contacts", contacts}, {NULL,NULL}
    };
    static const luaL_Reg audio[] = {{"set_mic", microphone}, {NULL,NULL}};
    luaL_newlib(vm, rtc);
    static const char *const intents[] = {"ACCEPT", "REJECT", "MUTE", "UNMUTE", "LEAVE"};
    for (unsigned i=0; i<sizeof(intents)/sizeof(intents[0]); ++i) {
        lua_pushinteger(vm, i + LUA_APP_ACCEPT);
        lua_setfield(vm, -2, intents[i]);
    }
    lua_setfield(vm, -2, "rtc");
    luaL_newlib(vm, audio);
    lua_setfield(vm, -2, "audio");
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

static bool unpack(char *dest, size_t capacity, const uint8_t *source, size_t size)
{
    size_t read = 0, write = 0;
    while (read < size) {
        uint8_t token = source[read++];
        size_t length = (token & 0x7fU) + ((token & 0x80U) ? 3U : 1U);
        if (length > capacity - write) return false;
        if (token & 0x80U) {
            if (size - read < 2) return false;
            size_t distance = (size_t)source[read] | (size_t)source[read + 1] << 8;
            read += 2;
            if (!distance || distance > write) return false;
            for (size_t i = 0; i < length; ++i) dest[write + i] = dest[write + i - distance];
        } else {
            if (length > size - read) return false;
            memcpy(dest + write, source + read, length);
            read += length;
        }
        write += length;
    }
    return write == capacity && !memchr(dest, '\0', capacity);
}

lua_app_result_t lua_app_open(lua_app_t *app, const lua_app_package_t *package,
                              lua_app_clock_t clock, void *context)
{
    if (!app || app->vm || !package || !package->source ||
        !package->length || package->length > LUA_APP_SOURCE_MAX ||
        package->expanded_length > LUA_APP_SOURCE_MAX || !clock) return LUA_APP_INVALID;
    *app = (lua_app_t){.clock = clock, .clock_context = context, .started = clock(context), .rtc = package->rtc};
    lua_State *vm = lua_newstate(allocate, app);
    if (!vm) return LUA_APP_MEMORY;
    app->vm = vm;
    *(lua_app_t **)lua_getextraspace(vm) = app;
    lua_sethook(vm, check_budget, LUA_MASKCOUNT, HOOK_INTERVAL);
    lua_app_package_t source = *package;
    char *expanded = NULL;
    lua_app_result_t status = LUA_APP_OK;
    if (package->expanded_length) {
        expanded = allocate(app, NULL, 0, package->expanded_length);
        if (!expanded) status = LUA_APP_MEMORY;
        else if (!unpack(expanded, package->expanded_length,
                         (const uint8_t *)package->source, package->length))
            status = LUA_APP_INVALID;
        source.source = expanded;
        source.length = package->expanded_length;
    }
    if (status == LUA_APP_OK) {
        lua_pushcfunction(vm, bootstrap);
        lua_pushlightuserdata(vm, &source);
        status = result(app, lua_pcall(vm, 1, 1, 0), LOAD_US);
    }
    if (expanded) allocate(app, expanded, package->expanded_length, 0);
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
