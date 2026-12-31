// SPDX-License-Identifier: MIT
#undef NDEBUG
#include "kit.h"
#include "xiaotai/lua_ui.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const lv_font_t *font(void *ctx, lua_ui_font_t kind, int px)
{
    (void)ctx;
    return kit_font(px, kind == LUA_UI_FONT_BOLD);
}

static lua_ui_t *mount_script(const char *handler)
{
    char source[2048], why[256];
    int n = snprintf(source, sizeof source,
        "return {api=1,id='test',name='test',uses={actions={'hangup'}},"
        "mount=function(ui) return ui.box{} end, %s}", handler);
    assert(n > 0 && (size_t)n < sizeof source);
    lua_ui_t *ui = NULL;
    lua_ui_host_t host = {.font = font};
    lua_ui_err_t err = lua_ui_open(&ui, &host, source, (size_t)n, "test.lua", why, sizeof why);
    if (err) fprintf(stderr, "%s\n", why);
    assert(!err && !lua_ui_has_hw_control(ui));
    assert(!lua_ui_mount(ui, lv_screen_active(), 320, 240));
    return ui;
}

static const xiaotai_hw_ctrl_cmd_t cmd = {
    .control = "k2", .slot = XIAOTAI_HW_CTRL_SLOT_K2, .action = XIAOTAI_HW_CTRL_ACTION_HOLD_START,
    .field = "方向", .value = "北", .req_id = "r",
    .generation = 7, .seq = UINT64_MAX, .ts_ms = 1798500000000ULL
};

static void fallback(lua_ui_t *ui, lua_ui_err_t err)
{
    xiaotai_hw_ctrl_ack_t reply = {.active = true, .ok = true, .message = "old"};
    assert(!lua_ui_hw_control(ui, &cmd, &reply));
    assert(!reply.active && !reply.ok && !reply.message[0]);
    assert(lua_ui_fault(ui, NULL) == err);
}

#define HANDLER(body) "hw_control=function(ui,c) " body " end"

int main(void)
{
    kit_open(320, 240);
    const char bad[] = "return {api=1,id='a',name='a',mount=function() end,hw_control=true}";
    lua_ui_host_t host = {.font = font};
    lua_ui_t *ui = NULL;
    assert(lua_ui_open(&ui, &host, bad, sizeof bad - 1, "bad.lua", NULL, 0) == LUA_UI_BAD_MANIFEST);
    assert(!ui && !lua_ui_has_hw_control(NULL));
    fallback(NULL, LUA_UI_OK);
    ui = mount_script(HANDLER(
        "if c.seq=='18446744073709551615' and c.ts==1798500000000 then "
        "return {active=true,ok=false,message=('🌐'):rep(160)} end"));
    assert(lua_ui_has_hw_control(ui));
    xiaotai_hw_ctrl_ack_t reply = {.generation = 1, .ok = true};
    assert(!lua_ui_hw_control(ui, NULL, &reply) && !reply.generation && !reply.ok);
    assert(!lua_ui_hw_control(ui, &cmd, NULL));
    const uint32_t callbacks = lua_ui_stats(ui).callbacks;
    lua_ui_pause(ui, true);
    assert(lua_ui_has_hw_control(ui));
    fallback(ui, LUA_UI_OK);
    assert(lua_ui_stats(ui).callbacks == callbacks);
    lua_ui_pause(ui, false);
    assert(lua_ui_has_hw_control(ui));
    assert(lua_ui_hw_control(ui, &cmd, &reply));
    assert(reply.active && !reply.ok && strlen(reply.message) == 640);
    assert(reply.generation == cmd.generation && !strcmp(reply.req_id, cmd.req_id) && !strcmp(reply.control, cmd.control));
    xiaotai_hw_ctrl_cmd_t stale = cmd;
    stale.generation = 0;
    assert(!lua_ui_hw_control(ui, &stale, &reply) && !reply.active && !reply.message[0]);
    assert(lua_ui_close(ui));

    ui = mount_script("");
    assert(!lua_ui_has_hw_control(ui));
    fallback(ui, LUA_UI_OK);
    assert(lua_ui_close(ui));

    static const struct { const char *handler; lua_ui_err_t fault; } cases[] = {
        {HANDLER("return nil"), LUA_UI_OK},
        {HANDLER("return true"), LUA_UI_OK},
        {HANDLER("return {ok=true}"), LUA_UI_OK},
        {HANDLER("return {active=true,ok=true,req_id='new'}"), LUA_UI_OK},
        {HANDLER("return {active=0,ok=true}"), LUA_UI_OK},
        {HANDLER("return {active=true,ok='false'}"), LUA_UI_OK},
        {HANDLER("return {active=true,ok=false,message=42}"), LUA_UI_OK},
        {HANDLER("return {active=true,ok=false,message=('中'):rep(161)}"), LUA_UI_OK},
        {HANDLER("return {active=true,ok=false,message=('🌐'):rep(161)}"), LUA_UI_OK},
        {HANDLER("return {active=true,ok=false,message='a\\0b'}"), LUA_UI_OK},
        {HANDLER("return {active=true,ok=false,message='\\255'}"), LUA_UI_OK},
        {HANDLER("error('broken')"), LUA_UI_SCRIPT},
        {HANDLER("while true do end"), LUA_UI_STEPS},
        {HANDLER("ui.post('hangup')"), LUA_UI_DENIED}
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        ui = mount_script(cases[i].handler);
        fallback(ui, cases[i].fault);
        assert(lua_ui_close(ui));
    }
    assert(!kit_posts());
    return 0;
}
