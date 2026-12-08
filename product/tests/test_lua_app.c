#define _POSIX_C_SOURCE 200809L
#include "xiaotai_lua_app.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static uint64_t clock_us(void *unused)
{
    (void)unused;
    struct timespec now;
    assert(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static uint64_t simulated_us(void *context)
{
    uint64_t *now = context;
    return (*now)++;
}

static uint64_t late_us(void *context)
{
    uint64_t *now = context;
    *now += 2100;
    return *now;
}

static lua_app_result_t load(lua_app_t *app, const char *source,
                             lua_app_clock_t clock, void *context)
{
    lua_app_package_t package = {.source=source, .length=strlen(source)};
    return lua_app_open(app, &package, clock, context);
}

static void check_failure(const char *source, lua_app_result_t expected)
{
    lua_app_t app = {0};
    uint64_t now = 0;
    int32_t saved[4] = {17};
    lua_app_input_t input = {.x=-1, .y=-1};
    lua_app_frame_t frame;
    assert(load(&app, source, simulated_us, &now) == LUA_APP_OK);
    lua_app_result_t status = lua_app_step(&app, &input, saved, &frame);
    if (status != expected) fprintf(stderr, "expected %s got %s\n",
                                     lua_app_result_name(expected), lua_app_result_name(status));
    assert(status == expected);
    assert(!app.vm && !app.bytes && app.peak <= LUA_APP_MEMORY_MAX);
    assert(frame.count == 0 && !frame.send && saved[0] == 17);
    assert(load(&app, "return function() host.rect(0,0,4,4,9) end",
                simulated_us, &now) == LUA_APP_OK);
    assert(lua_app_step(&app, &input, saved, &frame) == LUA_APP_OK && frame.count == 1);
    lua_app_close(&app);
    assert(!app.bytes);
}

static void check_budgets(void)
{
    lua_app_t app = {0};
    uint64_t now = 0;
    assert(load(&app, "while true do end", simulated_us, &now) == LUA_APP_INSTRUCTIONS);
    assert(load(&app, "return { broken", simulated_us, &now) == LUA_APP_INVALID);
    assert(load(&app, "\033Lua", simulated_us, &now) == LUA_APP_INVALID);
    assert(load(&app, "return function() local n=1 for i=1,60 do n=n+i end end",
                late_us, &now) == LUA_APP_OK);
    const lua_app_input_t in={.x=-1,.y=-1};
    const int32_t words[4]={0};
    lua_app_frame_t frame;
    assert(lua_app_step(&app, &in, words, &frame) == LUA_APP_TIME);
    check_failure("return function() host.store(1,99) while true do end end", LUA_APP_INSTRUCTIONS);
    check_failure("return function() local s='abcdef' for i=1,24 do s=s..s end end", LUA_APP_MEMORY);
    check_failure("return function() local function f() local a=0 return a+f() end f() end",
                  LUA_APP_MEMORY);
    check_failure("return function() io.open('a') end", LUA_APP_ERROR);
    check_failure("return function() for i=1,3 do host.rect(0,0,304,192,0) end end",
                  LUA_APP_DRAW_LIMIT);
    check_failure("return function() for i=1,65 do host.rect(0,0,1,1,0) end end",
                  LUA_APP_DRAW_LIMIT);
}

static void open_file(lua_app_t *app, const char *path, lua_app_clock_t clock, void *context)
{
    uint8_t data[LUA_APP_PACKAGE_MAX + 1];
    FILE *file = fopen(path, "rb");
    assert(file);
    size_t bytes = fread(data, 1, sizeof(data), file);
    assert(fclose(file) == 0);
    lua_app_package_t package;
    assert(lua_app_package(&package, data, bytes));
    assert(lua_app_open(app, &package, clock, context) == LUA_APP_OK);
    data[10] = 2;
    assert(!lua_app_package(&package, data, bytes));
    assert(!lua_app_package(&package, data, 12));
}

static void check_blocks(const char *path)
{
    lua_app_t app = {0};
    uint64_t now = 0;
    lua_app_frame_t frame;
    int32_t saved[4] = {0};
    lua_app_input_t input = {.x=-1,.y=-1};
    open_file(&app, path, simulated_us, &now);
    assert(lua_app_step(&app,&input,saved,&frame) == LUA_APP_OK);
    assert(frame.count == 2 && frame.scene[1].x == 24);
    input.x=60; input.y=70;
    assert(lua_app_step(&app,&input,saved,&frame) == LUA_APP_OK);
    assert(frame.scene[1].x == 60 && frame.scene[1].y == 70);
    printf("blocks peak=%zu bytes\n", app.peak);
    lua_app_close(&app);
}

static void check_aquarium(const char *path)
{
    lua_app_t app={0};
    uint64_t worst=0, vm_clock=0;
    unsigned shapes=0,pixels=0;
    lua_app_frame_t frame;
    int32_t saved[4]={0};
    lua_app_input_t input={.x=-1,.y=-1};
    open_file(&app,path,simulated_us,&vm_clock);
    for (int i=0;i<3000;++i) {
        input.ms=i*33;
        input.x=i%30==0?112:-1;
        input.y=i%30==0?92:-1;
        input.online=i>=1500 && i<2500;
        input.has_remote=input.online;
        input.remote=146 | 87<<9;
        uint64_t start=clock_us(NULL);
        assert(lua_app_step(&app,&input,saved,&frame) == LUA_APP_OK);
        uint64_t elapsed=clock_us(NULL)-start;
        if (worst<elapsed) worst=elapsed;
        if (shapes<frame.count) shapes=frame.count;
        if (pixels<frame.pixels) pixels=frame.pixels;
        assert(frame.send == input.online);
        memcpy(saved,frame.state,sizeof(saved));
    }
    assert(saved[0] > 0 && saved[0] <= 60);
    printf("aquarium frames=3000 peak=%zu bytes worst-host-us=%llu shapes=%u pixels=%u eaten=%ld\n",
           app.peak,(unsigned long long)worst,shapes,pixels,(long)saved[0]);
    lua_app_close(&app);
    open_file(&app,path,simulated_us,&vm_clock);
    assert(lua_app_step(&app,&input,saved,&frame) == LUA_APP_OK);
    assert(frame.state[0] == saved[0]);
    lua_app_close(&app);
}

static void check_pair(const char *path)
{
    lua_app_t apps[2]={0};
    uint64_t clock[2]={0};
    lua_app_frame_t frames[2];
    int32_t words[2][4]={{0}};
    unsigned home_shapes[2]={0};
    for (unsigned side=0;side<2;++side) open_file(&apps[side],path,simulated_us,&clock[side]);
    for (int frame=0;frame<200;++frame) {
        for (unsigned side=0;side<2;++side) {
            lua_app_input_t in={.ms=frame*33,.x=-1,.y=-1};
            in.online=frame>0 && frame<150;
            in.has_remote=in.online && frame>1;
            if (in.has_remote) in.remote=frames[side^1U].message;
            assert(lua_app_step(&apps[side],&in,words[side],&frames[side]) == LUA_APP_OK);
            memcpy(words[side],frames[side].state,sizeof(words[side]));
            if (frame==0) home_shapes[side]=frames[side].count;
            if (frame==35) assert(frames[side].count>home_shapes[side]);
            if (frame==199) assert(frames[side].count==home_shapes[side] && !frames[side].send);
        }
    }
    for (unsigned side=0;side<2;++side) lua_app_close(&apps[side]);
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    check_budgets();
    check_blocks(argv[1]);
    check_aquarium(argv[2]);
    check_pair(argv[2]);
    puts("Lua source, budget aborts, reopen, persistence, touch and authorized messages passed");
}
