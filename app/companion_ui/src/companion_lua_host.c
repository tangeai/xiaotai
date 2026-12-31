// SPDX-License-Identifier: MIT
/* Layer-1 Lua UI runtime host wiring for app/companion_ui.
 *
 * Compiled and linked ONLY when XIAOTAI_ENABLE_LUA_UI is enabled.
 * Strictly Layer-1: consumes only public app/common/port headers and
 * companion_ui_internal.h. Zero Flash/NVS access on the [ui] PSRAM stack:
 * save/load uses a leaf-locked RAM cache on [ui] and flushes asynchronously
 * on [owner] via xiaotai_setting_set_text() -> internal-RAM xiaotai_kv. */
#include "companion_lua_host.h"
#include "companion_ui_internal.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lvgl.h"
#include "xiaotai/at_command.h"
#include "xiaotai/framework.h"
#include "xiaotai/lua_ui.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_switch.h"
#include "xiaotai/ui_theme.h"

#define LUA_HOST_TAG "lua_host"
#define LUA_HOST_TEMPLATE_NAME "companion.lua"
#define LUA_HOST_VIEW_ID "lua.active"
#define COMP_INTENT_LUA_EXITED "companion.lua.exited"

#define LUA_SAVE_SLOT0_NAME "companion.lua.s0"
#define LUA_SAVE_SLOT0_KEY "lua_s0"
#define LUA_SAVE_SLOT1_NAME "companion.lua.s1"
#define LUA_SAVE_SLOT1_KEY "lua_s1"
#define LUA_SAVE_SLOT_MAX 63U
#define LUA_SAVE_ENTRIES_MAX 16U
#define LUA_SAVE_KEY_MAX 16U

#define LUA_KEY_QUEUE_CAP 16U
#define LUA_TICK_MS 20U
#define LUA_AT_WAIT_MS 2000U

#if !defined(XIAOTAI_UI_THEME_LCD320) || XIAOTAI_UI_THEME_LCD320 || \
    !defined(XIAOTAI_UI_THEME_LCD480) || XIAOTAI_UI_THEME_LCD480 || \
    !defined(XIAOTAI_UI_THEME_COMPACT) || XIAOTAI_UI_THEME_COMPACT
#define COMPANION_LUA_HAS_LCD_FONTS 1
LV_FONT_DECLARE(ui_font_cn_18);
LV_FONT_DECLARE(lcd_font_cn_26);
LV_FONT_DECLARE(lcd_font_num_48);
#else
#define COMPANION_LUA_HAS_LCD_FONTS 0
#endif

/* ----------------------------------------------------- Built-in samples */

/* Split >4 KB sample to avoid ISO C99/C11 overlength string warnings. */
static const char k_script_hello_part1[] =
    "-- SPDX-License-Identifier: MIT\n"
    "local pages\n"
    "return {\n"
    "  api = 1, id = \"hello\", name = \"你好\",\n"
    "  uses = {\n"
    "    states  = { \"revision\", \"call.state\", \"call.peer\", \"call.talking_s\", \"call.end_reason\", \"ai.state\", \"ptt\", \"ai_text\", \"online\", \"muted\",\n"
    "                \"provisioning\", \"setup_name\", \"setup_address\", \"binding.state\", \"binding.code\", \"room.state\", \"room_code\", \"room_members\", \"talker\" },\n"
    "    actions = { \"answer\", \"reject\", \"hangup\", \"ai_start\", \"ai_stop\", \"room_talk\", \"room_listen\", \"room_leave\", \"set_output\", \"bind_confirm\", \"bind_retry\", \"bind_cancel\" },\n"
    "  },\n"
    "  mount = function(ui)\n"
    "    local d = ui.dp\n"
    "    local ended = { local_reject=\"已拒绝\", local_hangup=\"通话已结束\", peer_cancel=\"对方已取消\", peer_reject=\"对方已拒绝\", peer_hangup=\"对方已挂断\",\n"
    "      ring_timeout=\"没有接听\", answer_timeout=\"接听超时\", handover_failed=\"没能接通\", cloud_failed=\"服务连接失败\", media_failed=\"声音连接失败\", busy_reject=\"对方正忙\" }\n"
    "    local setup = { waiting=\"等待手机连接\", connecting=\"正在连接网络\", rejected=\"密码不对，请重试\", saving=\"正在保存\", save_failed=\"保存失败，正在重试\", done=\"已连上，即将重启\" }\n"
    "    local function round(icon, color, dark, action, note)\n"
    "      return ui.box{ flex=\"column\", items=\"center\", gap=d(4),\n"
    "        ui.box{ w=d(60), h=d(60), radius=\"full\", bg=color, pressed={ bg=dark }, on_tap=action, ui.icon{ icon, size=d(30), color=\"#ffffff\", align=\"center\" } },\n"
    "        ui.text{ note, color=\"#cbd5e1\" } }\n"
    "    end\n"
    "    local function pill(words, action, hidden, color)\n"
    "      return ui.box{ hidden=hidden, on_tap=action, radius=\"full\", bg=color or \"#7c2d12\", pad={ d(6), d(18), d(6), d(18) }, ui.text{ words, color=\"#ffffff\" } }\n"
    "    end\n"
    "    local function line(net, online, room, talker, ai, ptt, text, reason, muted)\n"
    "      if net ~= \"off\" then return setup[net] end\n"
    "      if not online then return \"还没连上网\" end\n"
    "      if room == \"active\" then return ptt and \"你在说话，松开结束\" or talker ~= \"\" and talker .. \"在说话\" or \"多人对讲中，按住说话\" end\n"
    "      if ai == \"connecting\" then return \"正在接通\" end\n"
    "      if ai == \"active\" then return text ~= \"\" and text or \"说吧\" end\n"
    "      if ended[reason] then return ended[reason] end\n"
    "      return muted and \"扬声器已静音，点一下和我说话\" or \"点一下，和我说话\"\n"
    "    end\n"
    "    pages = ui.pages{ start=\"home\",\n"
    "      home = function()\n"
    "        local words = ui.text{ \"\", color=\"#7c2d12\", text_align=\"center\", w=\"86%\", page_ms=2500, lines=3 }\n"
    "        local ball = ui.box{ w=d(84), h=d(84), radius=\"full\", on_tap=function() if ui.state.ai.state == \"idle\" and ui.state.room.state ~= \"active\" then ui.post(\"ai_start\") end end,\n"
    "          bg=ui.bind({ \"ai.state\", \"ptt\", \"room.state\" }, function(ai, ptt, room) return room == \"active\" and ptt and \"#0284c7\" or room == \"active\" and \"#0d9488\" or ai == \"active\" and \"#f97316\" or \"#fb923c\" end),\n"
    "          on_press=function() if ui.state.room.state == \"active\" then ui.post(\"room_talk\") end end, on_release=function() if ui.state.room.state == \"active\" then ui.post(\"room_listen\") end end,\n"
    "          anim={ dy=d(-6), ms=1400, ease=\"in_out\", back=true, loop=true } }\n"
    "        local function refresh()\n"
    "          local s = ui.state\n"
    "          words:set{ line(s.provisioning, s.online, s.room.state, s.talker, s.ai.state, s.ptt, s.ai_text, s.call.end_reason, s.muted) }\n"
    "        end\n"
    "        ui.watch(\"revision\", refresh)\n"
    "        ui.after(0, refresh)\n"
    "        return ui.box{ w=\"fill\", h=\"fill\", bg={ \"#fff7ed\", \"#fed7aa\" }, flex=\"column\", justify=\"center\", items=\"center\", gap=d(12), ball, words,\n"
    "          pill(\"结束\", \"ai_stop\", ui.bind(\"ai.state\", { connecting=false, active=false, _=true }), \"#991b1b\"),\n"
    "          pill(\"退出对讲\", \"room_leave\", ui.bind(\"room.state\", function(r) return r ~= \"active\" end)),\n"
    "          pill(\"恢复声音\", function(ui) ui.post(\"set_output\", { muted=false }) end, ui.bind(\"muted\", function(m) return not m end)) }\n"
    "      end,\n";

static const char k_script_hello_part2[] =
    "      bind = function()\n"
    "        local body = ui.box{ w=\"fill\", flex=\"column\", items=\"center\", gap=d(10) }\n"
    "        local function rebuild(now)\n"
    "          body:clear(); local function say(t) body:add(ui.text{ t, color=\"#7c2d12\", text_align=\"center\", w=\"92%\" }) end\n"
    "          if now == \"waiting\" then\n"
    "            say(\"在手机上打开设备绑定页面\\n首次使用先注册，已有账号直接登录\\n选择「添加设备」，输入下方验证码\")\n"
    "            body:add(ui.text{ ui.bind(\"binding.code\"), font={ num=d(48), bold=true }, color=\"#7c2d12\", letter_gap=d(4) })\n"
    "          elseif now == \"pending_confirm\" then\n"
    "            say(\"手机上已经提交，是你在绑定吗？\"); body:add(ui.box{ flex=\"row\", gap=d(16), pill(\"是我，绑定\", \"bind_confirm\"), pill(\"不是我\", \"bind_cancel\", false, \"#991b1b\") })\n"
    "          elseif now == \"saving\" then say(\"正在保存\")\n"
    "          else say(\"没有绑定成功\"); body:add(pill(\"再试一次\", \"bind_retry\")) end\n"
    "        end\n"
    "        ui.watch(\"binding.state\", rebuild); ui.after(0, function() rebuild(ui.state.binding.state) end)\n"
    "        return ui.box{ w=\"fill\", h=\"fill\", bg={ \"#fff7ed\", \"#fed7aa\" }, flex=\"column\", justify=\"center\", items=\"center\", body }\n"
    "      end,\n"
    "      call = function()\n"
    "        local buttons = ui.box{ flex=\"row\", gap=d(48) }\n"
    "        local function rebuild(now)\n"
    "          buttons:clear()\n"
    "          if now == \"ringing\" then buttons:add(round(\"hangup\", \"#dc2626\", \"#991b1b\", \"reject\", \"拒绝\")); buttons:add(round(\"call\", \"#16a34a\", \"#166534\", \"answer\", \"接听\"))\n"
    "          else buttons:add(round(\"hangup\", \"#dc2626\", \"#991b1b\", \"hangup\", \"挂断\")) end\n"
    "        end\n"
    "        ui.watch(\"call.state\", function(now) if now ~= \"idle\" then rebuild(now) end end)\n"
    "        ui.after(0, function() rebuild(ui.state.call.state) end)\n"
    "        return ui.box{ w=\"fill\", h=\"fill\", bg=\"#0f172a\", flex=\"column\", justify=\"evenly\", items=\"center\",\n"
    "          ui.text{ ui.bind(\"call.peer\"), font=\"bold\", color=\"#ffffff\" },\n"
    "          ui.text{ ui.bind(\"call.state\", { ringing=\"来电\", dialing=\"正在呼叫\", answering=\"正在接听\", connecting=\"正在接通\", talking=\"通话中\", _=\"\" }), color=\"#cbd5e1\" },\n"
    "          ui.text{ ui.bind(\"call.talking_s\", ui.mmss), font={ num=d(36) }, color=\"#ffffff\", hidden=ui.bind(\"call.state\", function(s) return s ~= \"talking\" end) },\n"
    "          buttons }\n"
    "      end,\n"
    "    }\n"
    "    local function route()\n"
    "      local s, to = ui.state, \"home\"\n"
    "      if s.call.state ~= \"idle\" then to = \"call\" elseif s.provisioning == \"off\" and s.binding.state ~= \"unbound\" and s.binding.state ~= \"bound\" then to = \"bind\" end\n"
    "      if pages.now ~= to then pages:go(to, \"up\", 250) end\n"
    "    end\n"
    "    ui.watch(\"call.state\", route); ui.watch(\"binding.state\", route); ui.watch(\"provisioning\", route)\n"
    "    return pages\n"
    "  end,\n"
    "}\n";

static const char k_script_rig[] =
    "-- SPDX-License-Identifier: MIT\n"
    "return {\n"
    "  api = 1, id = \"rig\", name = \"会歪头的小家伙\",\n"
    "  uses = {},\n"
    "  mount = function(ui)\n"
    "    local k = ui.h / 240\n"
    "    local function px(n) return math.floor(n * k + 0.5) end\n"
    "    local function ear(x, flip)\n"
    "      return ui.shape{ x=px(x), y=px(-4), w=px(44), h=px(56), view={44,56}, d=\"M4 54C-2 22 6 4 22 2C38 4 46 22 40 54Z\", fill=\"#f59e0b\", pivot={ 0.5, 1 }, rotate=flip * 14,\n"
    "        anim={ rotate=flip * 22, ms=1100, back=true, loop=true, ease=\"in_out\", delay=140 } }\n"
    "    end\n"
    "    local function eye(x)\n"
    "      return ui.shape{ x=px(x), y=px(66), w=px(16), h=px(22), view={16,22}, d=\"M8 0C13 0 16 5 16 11C16 17 13 22 8 22C3 22 0 17 0 11C0 5 3 0 8 0Z\", fill=\"#3b1d0a\", pivot={ 0.5, 0.5 } }\n"
    "    end\n"
    "    local left, right = eye(42), eye(92)\n"
    "    local head = ui.rig{ w=px(150), h=px(140), pivot={ 0.5, 0.95 },\n"
    "      ear(4, -1), ear(102, 1),\n"
    "      ui.shape{ w=px(150), h=px(140), view={150,140}, d=\"M75 18C120 18 146 46 146 82C146 116 118 136 75 136C32 136 4 116 4 82C4 46 30 18 75 18Z\", fill=\"#fbbf24\" },\n"
    "      left, right,\n"
    "      ui.shape{ x=px(60), y=px(94), w=px(30), h=px(16), view={30,16}, d=\"M3 3C8 14 22 14 27 3\", stroke=\"#3b1d0a\", thick=4 },\n"
    "      ui.rig{ x=px(50), y=px(8), w=px(50), h=px(34), pivot={ 0.5, 0 }, anim={ rotate=-9, from={ rotate=9 }, ms=1300, back=true, loop=true, ease=\"in_out\", delay=90 },\n"
    "        ui.shape{ w=px(50), h=px(34), view={50,34}, d=\"M2 4C14 -2 36 -2 48 4C44 20 38 28 34 32C32 22 28 18 25 30C20 20 16 20 14 30C8 22 4 14 2 4Z\", fill=\"#b45309\" } },\n"
    "    }\n"
    "    ui.every(2600, function() for _, e in ipairs{ left, right } do e:to{ scale_y=0.1, ms=90, back=true, ease=\"in_out\" } end end)\n"
    "    local body = ui.box{ w=\"fill\", h=\"fill\", bg=\"#fef3c7\", flex=\"column\", justify=\"center\", items=\"center\", head }\n"
    "    ui.after(60, function() head:to{ rotate=8, from={ rotate=-8 }, ms=1300, back=true, loop=true, ease=\"in_out\" } end)\n"
    "    return body\n"
    "  end,\n"
    "}\n";

static const char k_script_tour[] =
    "-- SPDX-License-Identifier: MIT\n"
    "return {\n"
    "  api = 1, id = \"tour\", name = \"能力一览\",\n"
    "  uses = { states = { \"contacts\", \"members\", \"call.state\", \"volume_percent\" }, actions = { \"dial\", \"set_output\", \"hangup\" } },\n"
    "  mount = function(ui)\n"
    "    local d = ui.dp\n"
    "    local cat = { \"..#....#..\", \".#o#..#o#.\", \".#oo##oo#.\", \"#oooooooo#\", \"#o#oooo#o#\", \"#oooooooo#\", \"#ooo##ooo#\", \".#oooooo#.\", \"..######..\" }\n"
    "    local blink = { \"..#....#..\", \".#o#..#o#.\", \".#oo##oo#.\", \"#oooooooo#\", \"#oooooooo#\", \"#o#oooo#o#\", \"#ooo##ooo#\", \".#oooooo#.\", \"..######..\" }\n"
    "    local icons = {}\n"
    "    for _, n in ipairs{ \"mic\",\"mic_off\",\"call\",\"hangup\",\"video\",\"volume\",\"mute\",\"user\",\"users\",\"home\",\"wifi\",\"wifi_off\",\"check\",\"close\",\"plus\",\"back\",\"next\",\"play\",\"pause\",\"stop\",\"heart\",\"star\",\"bell\",\"moon\",\"sun\",\"chat\",\"settings\",\"dots\" } do\n"
    "      icons[#icons + 1] = ui.icon{ n, size=d(24), color=\"#1f2937\" }\n"
    "    end\n"
    "    return ui.box{ w=\"fill\", h=\"fill\", bg=\"#f8fafc\", pad=d(8), flex=\"column\", gap=d(6),\n"
    "      ui.box{ w=\"fill\", h=\"fit\", flex=\"row_wrap\", gap=d(6), icons },\n"
    "      ui.box{ w=\"fill\", h=d(64), flex=\"row\", gap=d(10), items=\"center\",\n"
    "        ui.sprite{ px=d(5), pal={ [\"#\"]=\"#1f2937\", o=\"#fb923c\" }, frames={ cat, cat, cat, blink }, fps=4 },\n"
    "        ui.arc{ w=d(56), h=d(56), from=-120, to=120, value=0.7, thick=d(7), color=\"#0ea5e9\", track=\"#e2e8f0\", round=true },\n"
    "        ui.shape{ w=d(60), h=d(40), view={60,40}, d=\"M0 30C10 5 20 5 30 20C40 35 50 30 60 8V40H0Z\", fill=\"#22c55e\", anim={ dx=d(8), ms=900, back=true, loop=true } },\n"
    "        ui.shape{ w=d(44), h=d(44), view={24,24}, d=\"O12 12 9 M8 10V10.1 M16 10V10.1 M8 15C10 17.5 14 17.5 16 15\", stroke=\"#a21caf\", thick=1.6, rotate=20 },\n"
    "        ui.line{ w=d(50), h=d(40), points={ 2,d(30), d(14),d(6), d(26),d(26), d(44),d(4) }, thick=d(3), color=\"#ef4444\", round=true } },\n"
    "      ui.box{ w=\"fill\", flex=\"row\", gap=d(8), items=\"center\",\n"
    "        ui.box{ w=d(46), h=d(40), radius=d(10), bg={ \"#f97316\", \"#facc15\", \"#22c55e\", dir=\"h\" } },\n"
    "        ui.box{ w=d(46), h=d(40), radius=d(10), bg=\"#ffffff\", shadow={ size=d(10), opa=0.25, y=d(3) }, border={ width=1, color=\"#e2e8f0\" } },\n"
    "        ui.box{ w=d(30), h=d(30), bg=\"#6366f1\", rotate=45, radius=d(4) },\n"
    "        ui.text{ \"09:41\", font={ num=d(32), bold=true }, color=\"#0f172a\" },\n"
    "        ui.text{ \"粗体字\", font=\"bold\", color=\"#be123c\" } },\n"
    "      ui.text{ \"很长的一句话会在两行之后变成省略号，这样就不会把下面的内容顶出屏幕，也不会盖住按钮，看着整整齐齐没有意外。\", lines=2, w=\"fill\", color=\"#334155\" },\n"
    "    }\n"
    "  end,\n"
    "}\n";

static const char k_script_water[] =
    "-- SPDX-License-Identifier: MIT\n"
    "local GOAL, REST = 8, 45 * 60\n"
    "local drink, undo\n"
    "return {\n"
    "  api = 1, id = \"water\", name = \"喝水打卡\",\n"
    "  uses = { states = { \"clock.valid\", \"clock.hour\", \"clock.minute\", \"clock.day\" } },\n"
    "  mount = function(ui)\n"
    "    local d = ui.dp\n"
    "    local cups, day, last, told = ui.load(\"cups\", 0), ui.load(\"day\", 0), ui.uptime(), false\n"
    "    local count = ui.text{ \"0\", font={ num=d(40), bold=true }, color=\"#0c4a6e\", align=\"center\" }\n"
    "    local ring = ui.arc{ w=d(112), h=d(112), value=0, thick=d(12), color=\"#0284c7\", track=\"#bae6fd\", round=true }\n"
    "    local hint = ui.text{ \"\", color=\"#0c4a6e\", w=\"92%\", lines=1, text_align=\"center\" }\n"
    "    local function tick()\n"
    "      local left = REST - (ui.uptime() - last)\n"
    "      if cups >= GOAL then hint:set{ \"今天喝够了\" }\n"
    "      elseif left > 0 then hint:set{ \"下一杯 \" .. ui.mmss(left) }\n"
    "      else\n"
    "        hint:set{ \"该喝水了\" }\n"
    "        if not told then told = true ui.chime(\"alert\") end\n"
    "      end\n"
    "    end\n"
    "    local function show(ms)\n"
    "      count:set{ tostring(cups) }\n"
    "      ring:to{ value=math.min(cups / GOAL, 1), ms=ms, ease=\"out\" }\n"
    "      tick()\n"
    "    end\n"
    "    local function change(n)\n"
    "      if cups + n < 0 or cups + n > 99 then return end\n"
    "      cups = cups + n; ui.save(\"cups\", cups)\n"
    "      if n > 0 then last, told = ui.uptime(), false ui.chime(cups == GOAL and \"done\" or \"tap\") end\n"
    "      show(300)\n"
    "    end\n"
    "    drink = function() change(1) end\n"
    "    undo = function() change(-1) end\n"
    "    local function today()\n"
    "      local now = ui.state.clock\n"
    "      if not now.valid or now.day == day then return end\n"
    "      if day ~= 0 then cups = 0 ui.save(\"cups\", 0) end\n"
    "      day = now.day; ui.save(\"day\", day); show(0)\n"
    "    end\n"
    "    ui.watch(\"clock.day\", today); ui.watch(\"clock.valid\", today)\n"
    "    ui.every(1000, tick)\n"
    "    ui.after(0, function() today() show(0) end)\n"
    "    return ui.box{ w=\"fill\", h=\"fill\", bg={ \"#f0f9ff\", \"#e0f2fe\" }, flex=\"column\", justify=\"center\", items=\"center\", gap=d(8),\n"
    "      ui.text{ ui.bind({ \"clock.valid\", \"clock.hour\", \"clock.minute\" }, function(ok, h, m) return ok and ui.mmss(h * 60 + m) or \"--:--\" end), font={ num=d(20) }, color=\"#0369a1\" },\n"
    "      ui.box{ w=d(112), h=d(112), radius=\"full\", pressed={ bg=\"#e0f2fe\" }, on_tap=drink, ring, count },\n"
    "      hint,\n"
    "      ui.touch and ui.box{ on_tap=undo, radius=\"full\", bg=\"#bae6fd\", pressed={ bg=\"#7dd3fc\" }, pad={ d(6), d(18), d(6), d(18) }, ui.text{ \"撤回一杯\", color=\"#0c4a6e\" } }\n"
    "        or ui.keys.main and ui.text{ \"主键记一杯，双击撤回\", color=\"#0369a1\" } }\n"
    "  end,\n"
    "  key = function(ui, key, event)\n"
    "    if key ~= \"main\" then return end\n"
    "    if event == \"tap\" then drink() elseif event == \"double\" then undo() end\n"
    "  end,\n"
    "}\n";

typedef struct {
    const char *name;
    const char *file;
    const char *part1;
    const char *part2;
} lua_builtin_script_t;

static const lua_builtin_script_t k_builtin_scripts[] = {
    {"hello", "hello.lua", k_script_hello_part1, k_script_hello_part2},
    {"rig", "rig.lua", k_script_rig, NULL},
    {"tour", "tour.lua", k_script_tour, NULL},
    {"water", "water.lua", k_script_water, NULL},
};

typedef enum {
    LUA_FAULT_SCRIPT = 0,
    LUA_FAULT_STEPS,
    LUA_FAULT_MEM,
    LUA_FAULT_TIME,
    LUA_FAULT_SIZE,
    LUA_FAULT_COUNT
} lua_fault_kind_t;

static const struct {
    const char *name;
    const char *source;
} k_fault_scripts[LUA_FAULT_COUNT] = {
    {"script",
     "return { api=1, id=\"f_script\", name=\"fault\", uses={}, mount=function(ui)\n"
     "  ui.after(0, function() error(\"at_lua_fault_script\") end)\n"
     "  return ui.box{ w=\"fill\", h=\"fill\" }\n"
     "end }\n"},
    {"steps",
     "return { api=1, id=\"f_steps\", name=\"fault\", uses={}, mount=function(ui)\n"
     "  ui.after(0, function() local n = 0 while true do n = n + 1 end end)\n"
     "  return ui.box{ w=\"fill\", h=\"fill\" }\n"
     "end }\n"},
    {"mem",
     "return { api=1, id=\"f_mem\", name=\"fault\", uses={}, mount=function(ui)\n"
     "  ui.after(0, function()\n"
     "    local t = {}\n"
     "    local s = string.rep(\"M\", 4096)\n"
     "    for i = 1, 200 do t[i] = s .. tostring(i) end\n"
     "  end)\n"
     "  return ui.box{ w=\"fill\", h=\"fill\" }\n"
     "end }\n"},
    {"time",
     "return { api=1, id=\"f_time\", name=\"fault\", uses={}, mount=function(ui)\n"
     "  ui.after(0, function()\n"
     "    local s = string.rep(\"T\", 256)\n"
     "    for i = 1, 200000 do s = string.reverse(s) end\n"
     "  end)\n"
     "  return ui.box{ w=\"fill\", h=\"fill\" }\n"
     "end }\n"},
    {"size", "return {}"},
};

/* --------------------------------------------------- Internal host state */

typedef enum {
    LUA_CMD_NONE = 0,
    LUA_CMD_LOAD,
    LUA_CMD_FAULT,
    LUA_CMD_STOP,
    LUA_CMD_COVER,
} lua_cmd_kind_t;

typedef struct {
    char key[LUA_SAVE_KEY_MAX];
    int32_t value;
    bool used;
} lua_save_entry_t;

typedef struct {
    lua_ui_key_t key;
    lua_ui_key_event_t ev;
} lua_key_item_t;

typedef struct {
    /* [ui]-only fields while template is open */
    const xiaotai_ui_host_t *ui_host;
    lv_obj_t *canvas_root;
    lv_obj_t *sw_root;
    lv_obj_t *manual_cover_obj;
    lv_timer_t *tick_timer;
    bool was_lua_active;
    uint32_t awaiting_fault_seq;
    uint32_t awaiting_rescue_seq;
    uint32_t base_switches;
    uint32_t base_fallbacks;
    uint32_t base_switch_covers;

    /* Protected by s_lock */
    ui_switch_t *sw;
    uint32_t req_seq;
    uint32_t done_seq;
    lua_cmd_kind_t req_cmd;
    int req_arg;
    bool req_pending;
    bool last_ok;
    uint32_t last_load_ms;

    lua_key_item_t key_q[LUA_KEY_QUEUE_CAP];
    uint8_t key_head;
    uint8_t key_tail;

    /* Telemetry snapshot (updated on [ui], read on [owner]/[console]) */
    bool mounted;
    bool lua_active;
    bool manual_covered;
    ui_cover_t switch_cover;
    lua_ui_err_t fault;
    uint32_t switches;
    uint32_t fallbacks;
    uint32_t switch_covers;
    uint32_t manual_covers;
    uint32_t last_fallback_ms;
    lua_ui_stats_t stats;
    char script_name[24];
    char last_msg[192];
    char last_log[96];
} companion_lua_host_t;

static companion_lua_host_t s_host;
static xiaotai_mutex_t s_lock;
static atomic_bool s_lock_ready;

static xiaotai_mutex_t s_save_lock;
static atomic_bool s_save_lock_ready;
static lua_save_entry_t s_saves[LUA_SAVE_ENTRIES_MAX];
static atomic_bool s_save_dirty;
static atomic_bool s_save_flush_queued;

static xiaotai_signal_t s_done_sig;
static atomic_bool s_done_sig_ready;

static atomic_bool s_wanted;
static atomic_bool s_covered;
static atomic_bool s_rescue_pending;
static atomic_uint s_rescue_seq;
static atomic_uint s_seed_seq;

/* Fallback LVGL face labels ([ui]-only). */
static lv_obj_t *s_fb_title;
static lv_obj_t *s_fb_detail;

/* [owner]-only raw main-key hold tracker for rescue in IDLE context. */
static bool s_rescue_key_down;
static bool s_rescue_key_fired;
static uint32_t s_rescue_down_ms;

static bool init_primitives_once(void)
{
    if (!atomic_load(&s_lock_ready)) {
        if (xiaotai_mutex_init(&s_lock) == XIAOTAI_OK) atomic_store(&s_lock_ready, true);
    }
    if (!atomic_load(&s_save_lock_ready)) {
        if (xiaotai_mutex_init(&s_save_lock) == XIAOTAI_OK) atomic_store(&s_save_lock_ready, true);
    }
    if (!atomic_load(&s_done_sig_ready)) {
        if (xiaotai_signal_init(&s_done_sig) == XIAOTAI_OK) atomic_store(&s_done_sig_ready, true);
    }
    return atomic_load(&s_lock_ready) && atomic_load(&s_save_lock_ready) && atomic_load(&s_done_sig_ready);
}

static void notify_cmd_done(void)
{
    if (atomic_load(&s_done_sig_ready)) xiaotai_signal_give(&s_done_sig);
}

static bool lock_host(void)
{
    if (!atomic_load(&s_lock_ready)) return false;
    return xiaotai_mutex_lock(&s_lock, XIAOTAI_WAIT_FOREVER);
}

static void unlock_host(void) { xiaotai_mutex_unlock(&s_lock); }

static bool lock_saves(void)
{
    if (!atomic_load(&s_save_lock_ready)) return false;
    return xiaotai_mutex_lock(&s_save_lock, XIAOTAI_WAIT_FOREVER);
}

static void unlock_saves(void) { xiaotai_mutex_unlock(&s_save_lock); }

/* ------------------------------------------- PSRAM-safe RAM + KV saves */

static bool valid_save_key(const char *key)
{
    if (!key || !key[0]) return false;
    size_t n = 0U;
    for (; key[n] != '\0'; ++n) {
        if (n + 1U >= LUA_SAVE_KEY_MAX) return false;
        const unsigned char c = (unsigned char)key[n];
        const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                        (c >= 'a' && c <= 'z') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return n > 0U;
}

static bool pack_saves_locked(char s0[LUA_SAVE_SLOT_MAX + 1U], char s1[LUA_SAVE_SLOT_MAX + 1U])
{
    size_t u0 = 0U, u1 = 0U;
    s0[0] = '\0';
    s1[0] = '\0';
    for (size_t i = 0U; i < LUA_SAVE_ENTRIES_MAX; ++i) {
        if (!s_saves[i].used) continue;
        char entry[40];
        const int n = snprintf(entry, sizeof entry, "%s=%" PRId32 ";", s_saves[i].key, s_saves[i].value);
        if (n <= 0 || (size_t)n >= sizeof entry) return false;
        const size_t len = (size_t)n;
        if (u0 + len <= LUA_SAVE_SLOT_MAX) {
            memcpy(s0 + u0, entry, len + 1U);
            u0 += len;
        } else if (u1 + len <= LUA_SAVE_SLOT_MAX) {
            memcpy(s1 + u1, entry, len + 1U);
            u1 += len;
        } else {
            return false;
        }
    }
    return true;
}

static void parse_saves_locked(const char *text)
{
    if (!text || !text[0]) return;
    const char *p = text;
    while (*p) {
        const char *eq = strchr(p, '=');
        if (!eq) break;
        const char *semi = strchr(eq + 1, ';');
        const char *end = semi ? semi : (eq + 1 + strlen(eq + 1));
        const size_t klen = (size_t)(eq - p);
        if (klen > 0U && klen < LUA_SAVE_KEY_MAX) {
            char key[LUA_SAVE_KEY_MAX];
            memcpy(key, p, klen);
            key[klen] = '\0';
            if (valid_save_key(key) && end > eq + 1 && (size_t)(end - (eq + 1)) < 16U) {
                char vbuf[16];
                const size_t vlen = (size_t)(end - (eq + 1));
                memcpy(vbuf, eq + 1, vlen);
                vbuf[vlen] = '\0';
                errno = 0;
                char *ep = NULL;
                const long v = strtol(vbuf, &ep, 10);
                if (errno == 0 && ep && *ep == '\0' && v >= INT32_MIN && v <= INT32_MAX) {
                    int free_idx = -1;
                    bool placed = false;
                    for (size_t i = 0U; i < LUA_SAVE_ENTRIES_MAX; ++i) {
                        if (s_saves[i].used && strcmp(s_saves[i].key, key) == 0) {
                            s_saves[i].value = (int32_t)v;
                            placed = true;
                            break;
                        }
                        if (!s_saves[i].used && free_idx < 0) free_idx = (int)i;
                    }
                    if (!placed && free_idx >= 0) {
                        s_saves[free_idx].used = true;
                        memcpy(s_saves[free_idx].key, key, klen + 1U);
                        s_saves[free_idx].value = (int32_t)v;
                    }
                }
            }
        }
        p = semi ? (semi + 1) : end;
    }
}

static size_t count_saves(void)
{
    size_t n = 0U;
    if (!lock_saves()) return 0U;
    for (size_t i = 0U; i < LUA_SAVE_ENTRIES_MAX; ++i) {
        if (s_saves[i].used) ++n;
    }
    unlock_saves();
    return n;
}

static void lua_saves_flush_owner(void *ctx)
{
    (void)ctx;
    atomic_store(&s_save_flush_queued, false);
    while (atomic_exchange(&s_save_dirty, false)) {
        char b0[LUA_SAVE_SLOT_MAX + 1U] = {0};
        char b1[LUA_SAVE_SLOT_MAX + 1U] = {0};
        if (!lock_saves()) return;
        const bool ok = pack_saves_locked(b0, b1);
        unlock_saves();
        if (!ok) return;
        (void)xiaotai_setting_set_text(LUA_SAVE_SLOT0_NAME, b0);
        (void)xiaotai_setting_set_text(LUA_SAVE_SLOT1_NAME, b1);
    }
}

static void schedule_saves_flush(void)
{
    atomic_store(&s_save_dirty, true);
    if (xiaotai_on_owner()) {
        lua_saves_flush_owner(NULL);
        return;
    }
    if (!atomic_exchange(&s_save_flush_queued, true)) {
        if (xiaotai_run(lua_saves_flush_owner, NULL) != XIAOTAI_OK) {
            atomic_store(&s_save_flush_queued, false);
        }
    }
}

static bool lua_saves_put(const char *key, int32_t value)
{
    if (!valid_save_key(key) || !lock_saves()) return false;
    int idx = -1;
    int free_idx = -1;
    for (size_t i = 0U; i < LUA_SAVE_ENTRIES_MAX; ++i) {
        if (s_saves[i].used && strcmp(s_saves[i].key, key) == 0) {
            idx = (int)i;
            break;
        }
        if (!s_saves[i].used && free_idx < 0) free_idx = (int)i;
    }
    lua_save_entry_t prev = {0};
    bool had = false;
    if (idx >= 0) {
        if (s_saves[idx].value == value) {
            unlock_saves();
            return true;
        }
        prev = s_saves[idx];
        had = true;
        s_saves[idx].value = value;
    } else if (free_idx >= 0) {
        idx = free_idx;
        s_saves[idx].used = true;
        companion_copy(s_saves[idx].key, sizeof s_saves[idx].key, key);
        s_saves[idx].value = value;
    } else {
        unlock_saves();
        return false;
    }

    char b0[LUA_SAVE_SLOT_MAX + 1U];
    char b1[LUA_SAVE_SLOT_MAX + 1U];
    if (!pack_saves_locked(b0, b1)) {
        if (had) s_saves[idx] = prev;
        else memset(&s_saves[idx], 0, sizeof s_saves[idx]);
        unlock_saves();
        return false;
    }
    unlock_saves();
    schedule_saves_flush();
    return true;
}

static void lua_saves_clear(void)
{
    if (!lock_saves()) return;
    memset(s_saves, 0, sizeof s_saves);
    unlock_saves();
    schedule_saves_flush();
}

/* ------------------------------------------- lua_ui_host_t callbacks [ui] */

static const lv_font_t *lua_host_font(void *ctx, lua_ui_font_t kind, int px)
{
    (void)ctx;
    const bool numeric = (kind == LUA_UI_FONT_NUM || kind == LUA_UI_FONT_NUM_BOLD);
    if (numeric) {
        if (px >= 40) {
#if defined(LV_FONT_MONTSERRAT_48) && LV_FONT_MONTSERRAT_48
            return &lv_font_montserrat_48;
#elif COMPANION_LUA_HAS_LCD_FONTS
            return &lcd_font_num_48;
#endif
        }
        if (px >= 24) {
#if defined(LV_FONT_MONTSERRAT_28) && LV_FONT_MONTSERRAT_28
            return &lv_font_montserrat_28;
#elif COMPANION_LUA_HAS_LCD_FONTS
            return &lcd_font_cn_26;
#endif
        }
#if defined(LV_FONT_MONTSERRAT_20) && LV_FONT_MONTSERRAT_20
        return &lv_font_montserrat_20;
#elif COMPANION_LUA_HAS_LCD_FONTS
        return &ui_font_cn_18;
#else
        return LV_FONT_DEFAULT;
#endif
    }
#if COMPANION_LUA_HAS_LCD_FONTS
    if (px >= 24) return &lcd_font_cn_26;
    return &ui_font_cn_18;
#else
    if (px >= 40) {
#if defined(LV_FONT_MONTSERRAT_48) && LV_FONT_MONTSERRAT_48
        return &lv_font_montserrat_48;
#endif
    }
    if (px >= 24) {
#if defined(LV_FONT_MONTSERRAT_28) && LV_FONT_MONTSERRAT_28
        return &lv_font_montserrat_28;
#endif
    }
#if defined(LV_FONT_MONTSERRAT_20) && LV_FONT_MONTSERRAT_20
    return &lv_font_montserrat_20;
#else
    return LV_FONT_DEFAULT;
#endif
#endif
}

static uint64_t lua_host_now_us(void *ctx)
{
    (void)ctx;
    const int64_t t = xiaotai_time_us();
    return t > 0 ? (uint64_t)t : 0U;
}

/* Days since 1970-01-01 (Howard Hinnant civil-to-days). */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= (m <= 2U);
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153U * (m + (m > 2U ? (unsigned)-3 : 9U)) + 2U) / 5U + d - 1U;
    const unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static bool lua_host_clock(void *ctx, int64_t *local_s)
{
    (void)ctx;
    if (!local_s) return false;
    const time_t now = time(NULL);
    /* Require a synchronized calendar clock (2024-01-01T00:00:00Z or later). */
    if (now < (time_t)INT64_C(1704067200)) return false;
    struct tm lt;
    memset(&lt, 0, sizeof lt);
#if defined(_WIN32)
    if (localtime_s(&lt, &now) != 0) return false;
#else
    if (!localtime_r(&now, &lt)) return false;
#endif
    const int64_t days = days_from_civil((int64_t)lt.tm_year + 1900,
                                         (unsigned)(lt.tm_mon + 1),
                                         (unsigned)lt.tm_mday);
    const int64_t sec = (int64_t)lt.tm_hour * 3600 + (int64_t)lt.tm_min * 60 + (int64_t)lt.tm_sec;
    *local_s = days * 86400 + sec;
    return true;
}

static uint32_t next_lua_seed(void)
{
    const uint64_t t = (uint64_t)xiaotai_time_us();
    const uint32_t n = atomic_fetch_add(&s_seed_seq, 1U) + 1U;
    uint32_t x = (uint32_t)(t ^ (t >> 32)) ^ (n * UINT32_C(0x9e3779b9));
    x ^= x >> 16;
    x *= UINT32_C(0x7feb352d);
    x ^= x >> 15;
    x *= UINT32_C(0x846ca68b);
    x ^= x >> 16;
    return x ? x : 1U;
}

static bool lua_host_load(void *ctx, const char *key, int32_t *value)
{
    (void)ctx;
    if (!key || !value || !lock_saves()) return false;
    bool found = false;
    for (size_t i = 0U; i < LUA_SAVE_ENTRIES_MAX; ++i) {
        if (s_saves[i].used && strcmp(s_saves[i].key, key) == 0) {
            *value = s_saves[i].value;
            found = true;
            break;
        }
    }
    unlock_saves();
    return found;
}

static void lua_host_save(void *ctx, const char *key, int32_t value)
{
    (void)ctx;
    (void)lua_saves_put(key, value);
}

static void lua_host_log(void *ctx, const char *text)
{
    companion_lua_host_t *h = ctx;
    if (!text) return;
    XIAOTAI_LOGI("lua_ui", "%s", text);
    if (h && lock_host()) {
        companion_copy(h->last_log, sizeof h->last_log, text);
        unlock_host();
    }
}

static void lua_host_defer_refresh(void *ctx, lv_obj_t *holder, bool defer)
{
    companion_lua_host_t *h = ctx;
    if (h && h->ui_host && holder) {
        (void)xiaotai_ui_host_defer_refresh(h->ui_host, holder, defer);
    }
}

static lua_ui_host_t build_lua_host(companion_lua_host_t *h)
{
    const xiaotai_ui_surface_t *surf = h->ui_host ? xiaotai_ui_host_display(h->ui_host) : NULL;
    const bool touch = surf && ((surf->flags & XIAOTAI_UI_SURFACE_HAS_TOUCH) != 0U);
    const companion_ui_state_t *st = companion_ui_state();
    uint32_t keys = st ? st->cfg.declared_keys : 0U;
    if (!keys) keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN);
    const lua_ui_full_t full = (st && !st->cfg.full_ui_capable) ? LUA_UI_FULL_NO : LUA_UI_FULL_YES;
    return (lua_ui_host_t){
        .ctx = h,
        .font = lua_host_font,
        .load = lua_host_load,
        .save = lua_host_save,
        .log = lua_host_log,
        .alloc = NULL, /* defaults to xiaotai_mem_alloc(XIAOTAI_MEM_BULK) */
        .now_us = lua_host_now_us,
        .clock = lua_host_clock,
        .chime = NULL,
        .chime_stop = NULL,
        .seed = next_lua_seed(),
        .touch = touch,
        .keys = keys,
        .full = full,
        .defer_refresh = lua_host_defer_refresh,
    };
}

/* ------------------------------------------- Built-in C fallback face [ui] */

static const lv_font_t *fallback_font(void)
{
#if COMPANION_LUA_HAS_LCD_FONTS
    return &ui_font_cn_18;
#else
    return LV_FONT_DEFAULT;
#endif
}

static bool fallback_mount(lv_obj_t *root, int w, int h)
{
    if (!root) return false;
    lv_obj_t *panel = lv_obj_create(root);
    if (!panel) return false;
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, w, h);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x0f172a), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(panel, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(panel, 10, 0);

    s_fb_title = lv_label_create(panel);
    s_fb_detail = lv_label_create(panel);
    if (!s_fb_title || !s_fb_detail) {
        s_fb_title = NULL;
        s_fb_detail = NULL;
        return false;
    }
    const lv_font_t *font = fallback_font();
    lv_obj_set_style_text_font(s_fb_title, font, 0);
    lv_obj_set_style_text_color(s_fb_title, lv_color_white(), 0);
    lv_label_set_text(s_fb_title, "内置界面");
    lv_obj_set_style_text_font(s_fb_detail, font, 0);
    lv_obj_set_style_text_color(s_fb_detail, lv_color_hex(0xcbd5e1), 0);
    lv_label_set_text(s_fb_detail, "");
    return true;
}

static void fallback_update(const xiaotai_ui_snapshot_t *now, const xiaotai_ui_snapshot_t *prev)
{
    (void)prev;
    if (!now || !s_fb_title || !s_fb_detail) return;
    if (now->call.state != XIAOTAI_UI_CALL_IDLE) {
        lv_label_set_text(s_fb_title,
                          now->call.state == XIAOTAI_UI_CALL_RINGING ? "来电提醒" : "通话中");
        lv_label_set_text(s_fb_detail, now->call.peer[0] ? now->call.peer : "内置通话接管");
    } else if (now->provisioning != XIAOTAI_UI_SETUP_OFF) {
        lv_label_set_text(s_fb_title, "设备配网");
        lv_label_set_text(s_fb_detail, now->setup_name[0] ? now->setup_name : "配网进行中");
    } else if (now->binding.state != XIAOTAI_UI_BOUND && now->binding.state != XIAOTAI_UI_UNBOUND) {
        lv_label_set_text(s_fb_title, "设备绑定");
        lv_label_set_text(s_fb_detail, now->binding.code[0] ? now->binding.code : "绑定处理中");
    } else {
        lv_label_set_text(s_fb_title, "正在返回内置界面");
        lv_label_set_text(s_fb_detail, "");
    }
}

static void fallback_unmount(void)
{
    s_fb_title = NULL;
    s_fb_detail = NULL;
    s_rescue_key_down = false;
    s_rescue_key_fired = false;
    s_rescue_down_ms = 0U;
}

static const ui_face_t k_fallback_face = {
    .id = "companion.fallback",
    .mount = fallback_mount,
    .update = fallback_update,
    .unmount = fallback_unmount,
};

/* ------------------------------------------- [ui] telemetry & commands */

static void sync_telemetry_ui(companion_lua_host_t *h)
{
    ui_switch_report_t rep = {0};
    lua_ui_stats_t stats = {0};
    bool active = false;
    const char *id = NULL;
    if (h->sw) {
        rep = ui_switch_report(h->sw);
        active = ui_switch_lua_active(h->sw);
        lua_ui_t *lua = ui_switch_lua(h->sw);
        if (lua) {
            stats = lua_ui_stats(lua);
            id = lua_ui_id(lua);
        }
    }
    const bool manual = h->manual_cover_obj != NULL;
    atomic_store(&s_covered, (rep.cover != UI_COVER_NONE) || manual);
    if (!lock_host()) return;
    h->mounted = (h->sw != NULL);
    h->lua_active = active;
    h->manual_covered = manual;
    h->switch_cover = rep.cover;
    h->switches = h->base_switches + rep.switches;
    h->fallbacks = h->base_fallbacks + rep.fallbacks;
    h->switch_covers = h->base_switch_covers + rep.covers;
    if (rep.reason != LUA_UI_OK || active) h->fault = rep.reason;
    if (rep.last_fallback_ms) h->last_fallback_ms = rep.last_fallback_ms;
    if (rep.message[0]) companion_copy(h->last_msg, sizeof h->last_msg, rep.message);
    h->stats = stats;
    if (active && id && id[0]) companion_copy(h->script_name, sizeof h->script_name, id);
    else if (!active) h->script_name[0] = '\0';
    unlock_host();
}

static void apply_manual_cover_ui(companion_lua_host_t *h, bool enable)
{
    if (!h->sw || !h->canvas_root || !h->sw_root) return;
    if (enable) {
        if (h->manual_cover_obj) return;
        lua_ui_t *lua = ui_switch_lua(h->sw);
        if (lua) lua_ui_pause(lua, true);
        lv_obj_add_flag(h->sw_root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_t *cover = lv_obj_create(h->canvas_root);
        if (cover) {
            lv_obj_remove_style_all(cover);
            lv_obj_set_size(cover, lv_obj_get_width(h->canvas_root), lv_obj_get_height(h->canvas_root));
            lv_obj_set_style_bg_color(cover, lv_color_hex(0x1e293b), 0);
            lv_obj_set_style_bg_opa(cover, LV_OPA_COVER, 0);
            lv_obj_t *lbl = lv_label_create(cover);
            if (lbl) {
                lv_obj_set_style_text_font(lbl, fallback_font(), 0);
                lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
                lv_label_set_text(lbl, "模拟来电覆盖中");
                lv_obj_center(lbl);
            }
            h->manual_cover_obj = cover;
            if (lock_host()) {
                ++h->manual_covers;
                unlock_host();
            }
        } else {
            lv_obj_remove_flag(h->sw_root, LV_OBJ_FLAG_HIDDEN);
            if (lua) lua_ui_pause(lua, false);
        }
    } else {
        if (!h->manual_cover_obj) return;
        lv_obj_delete(h->manual_cover_obj);
        h->manual_cover_obj = NULL;
        lv_obj_remove_flag(h->sw_root, LV_OBJ_FLAG_HIDDEN);
        lua_ui_t *lua = ui_switch_lua(h->sw);
        if (lua) {
            lua_ui_pause(lua, false);
            xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
            if (xiaotai_ui_snapshot(&snap) == XIAOTAI_OK) lua_ui_update(lua, &snap);
        }
    }
}

static lua_ui_err_t load_builtin_ui(companion_lua_host_t *h, int idx, uint32_t *out_ms)
{
    const lua_builtin_script_t *sc = &k_builtin_scripts[idx];
    const lua_ui_host_t host = build_lua_host(h);
    const int64_t t0 = xiaotai_time_us();
    lua_ui_err_t err = LUA_UI_BAD_SOURCE;
    if (sc->part2) {
        const size_t n1 = strlen(sc->part1);
        const size_t n2 = strlen(sc->part2);
        char *buf = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, n1 + n2 + 1U);
        if (!buf) {
            err = LUA_UI_MEMORY;
        } else {
            memcpy(buf, sc->part1, n1);
            memcpy(buf + n1, sc->part2, n2 + 1U);
            err = ui_switch_to_lua(h->sw, &host, buf, n1 + n2, sc->file);
            xiaotai_mem_free(buf);
        }
    } else {
        err = ui_switch_to_lua(h->sw, &host, sc->part1, strlen(sc->part1), sc->file);
    }
    const int64_t dt = xiaotai_time_us() - t0;
    if (out_ms) *out_ms = dt > 0 ? (uint32_t)(dt / 1000) : 0U;
    return err;
}

static void process_pending_cmd_ui(companion_lua_host_t *h)
{
    lua_cmd_kind_t cmd = LUA_CMD_NONE;
    int arg = 0;
    uint32_t seq = 0U;
    if (!lock_host()) return;
    if (h->req_pending) {
        cmd = h->req_cmd;
        arg = h->req_arg;
        seq = h->req_seq;
        h->req_pending = false;
    }
    unlock_host();
    if (cmd == LUA_CMD_NONE || !h->sw) return;

    if (cmd == LUA_CMD_LOAD) {
        apply_manual_cover_ui(h, false);
        h->awaiting_fault_seq = 0U;
        h->awaiting_rescue_seq = 0U;
        uint32_t ms = 0U;
        const lua_ui_err_t err = load_builtin_ui(h, arg, &ms);
        h->was_lua_active = ui_switch_lua_active(h->sw);
        sync_telemetry_ui(h);
        if (lock_host()) {
            h->last_ok = (err == LUA_UI_OK);
            h->fault = err;
            h->last_load_ms = ms;
            h->done_seq = seq;
            unlock_host();
        }
        notify_cmd_done();
        if (err != LUA_UI_OK && !h->was_lua_active && h->ui_host) {
            xiaotai_ui_host_post(h->ui_host, COMP_INTENT_LUA_EXITED, (int32_t)err, NULL);
        }
    } else if (cmd == LUA_CMD_FAULT) {
        apply_manual_cover_ui(h, false);
        h->awaiting_rescue_seq = 0U;
        const lua_ui_host_t host = build_lua_host(h);
        const char *src = k_fault_scripts[arg].source;
        const size_t len = (arg == LUA_FAULT_SIZE) ? (LUA_UI_SOURCE_MAX + 1U) : strlen(src);
        const lua_ui_err_t err = ui_switch_to_lua(h->sw, &host, src, len, "fault_probe.lua");
        h->was_lua_active = ui_switch_lua_active(h->sw);
        sync_telemetry_ui(h);
        if (err != LUA_UI_OK) {
            if (lock_host()) {
                h->last_ok = false;
                h->fault = err;
                h->done_seq = seq;
                unlock_host();
            }
            notify_cmd_done();
            if (!h->was_lua_active && h->ui_host) {
                xiaotai_ui_host_post(h->ui_host, COMP_INTENT_LUA_EXITED, (int32_t)err, NULL);
            }
        } else {
            /* Fault triggers inside ui.after(0, ...) on a subsequent LVGL tick. */
            h->awaiting_fault_seq = seq;
        }
    } else if (cmd == LUA_CMD_STOP) {
        apply_manual_cover_ui(h, false);
        h->awaiting_fault_seq = 0U;
        h->awaiting_rescue_seq = 0U;
        ui_switch_to_c(h->sw, NULL);
        h->was_lua_active = false;
        sync_telemetry_ui(h);
        if (lock_host()) {
            h->last_ok = true;
            h->done_seq = seq;
            unlock_host();
        }
        notify_cmd_done();
    } else if (cmd == LUA_CMD_COVER) {
        apply_manual_cover_ui(h, arg != 0);
        sync_telemetry_ui(h);
        if (lock_host()) {
            h->last_ok = true;
            h->done_seq = seq;
            unlock_host();
        }
        notify_cmd_done();
    }
}

static void drain_keys_ui(companion_lua_host_t *h)
{
    if (!h->sw) return;
    for (;;) {
        lua_key_item_t item = {0};
        bool has = false;
        if (!lock_host()) break;
        if (h->key_tail != h->key_head) {
            item = h->key_q[h->key_tail % LUA_KEY_QUEUE_CAP];
            h->key_tail = (uint8_t)(h->key_tail + 1U);
            has = true;
        }
        unlock_host();
        if (!has) break;
        if (!h->manual_cover_obj) ui_switch_key(h->sw, item.key, item.ev);
    }
}

static void on_switch_tick(lv_timer_t *timer)
{
    companion_lua_host_t *h = lv_timer_get_user_data(timer);
    if (!h || !h->sw) return;

    if (atomic_load(&s_save_dirty) && !atomic_load(&s_save_flush_queued)) {
        schedule_saves_flush();
    }

    process_pending_cmd_ui(h);
    drain_keys_ui(h);

    if (atomic_exchange(&s_rescue_pending, false)) {
        ui_switch_rescue(h->sw);
    }
    const uint32_t rseq = atomic_exchange(&s_rescue_seq, 0U);
    if (rseq) h->awaiting_rescue_seq = rseq;

    ui_switch_tick(h->sw);

    const bool now_active = ui_switch_lua_active(h->sw);
    const ui_switch_report_t rep = ui_switch_report(h->sw);
    sync_telemetry_ui(h);

    if (h->was_lua_active && !now_active) {
        h->was_lua_active = false;
        apply_manual_cover_ui(h, false);
        const uint32_t fseq = h->awaiting_fault_seq;
        const uint32_t qseq = h->awaiting_rescue_seq;
        h->awaiting_fault_seq = 0U;
        h->awaiting_rescue_seq = 0U;
        if (lock_host()) {
            h->fault = rep.reason;
            if (fseq > h->done_seq) h->done_seq = fseq;
            if (qseq > h->done_seq) h->done_seq = qseq;
            unlock_host();
        }
        notify_cmd_done();
        if (h->ui_host) {
            xiaotai_ui_host_post(h->ui_host, COMP_INTENT_LUA_EXITED, (int32_t)rep.reason, NULL);
        }
    } else if (!now_active && h->awaiting_rescue_seq) {
        const uint32_t qseq = h->awaiting_rescue_seq;
        h->awaiting_rescue_seq = 0U;
        if (lock_host()) {
            if (qseq > h->done_seq) h->done_seq = qseq;
            unlock_host();
        }
        notify_cmd_done();
        if (h->ui_host) {
            xiaotai_ui_host_post(h->ui_host, COMP_INTENT_LUA_EXITED, (int32_t)rep.reason, NULL);
        }
    }
}

/* ------------------------------------------- Custom LVGL template [ui] */

static int lua_template_match(const xiaotai_ui_surface_t *display)
{
    if (!display || display->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565) return 0;
    if (display->flags & XIAOTAI_UI_SURFACE_SLOW_REFRESH) return 0;
    if (display->width < 128U || display->height < 128U) return 0;
    return 100;
}

static xiaotai_err_t lua_template_open(const xiaotai_ui_host_t *host, const xiaotai_ui_canvas_t *canvas,
                                       const xiaotai_ui_layer_t *layer, void **state)
{
    (void)layer;
    if (!host || !canvas || !canvas->root || !state) return XIAOTAI_ERR_INVALID_ARG;
    companion_lua_host_t *h = &s_host;

    lv_obj_t *root = (lv_obj_t *)canvas->root;
    lv_obj_t *sw_root = lv_obj_create(root);
    if (!sw_root) return XIAOTAI_ERR_NO_MEM;
    lv_obj_remove_style_all(sw_root);
    lv_obj_set_size(sw_root, canvas->width, canvas->height);
    lv_obj_remove_flag(sw_root, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    ui_switch_t *sw = ui_switch_create(sw_root, canvas->width, canvas->height, &k_fallback_face);
    if (!sw) {
        lv_obj_delete(sw_root);
        return XIAOTAI_ERR_NO_MEM;
    }

    lv_timer_t *timer = lv_timer_create(on_switch_tick, LUA_TICK_MS, h);
    if (!timer) {
        ui_switch_destroy(sw);
        lv_obj_delete(sw_root);
        return XIAOTAI_ERR_NO_MEM;
    }

    h->ui_host = host;
    h->canvas_root = root;
    h->sw_root = sw_root;
    h->manual_cover_obj = NULL;
    h->tick_timer = timer;
    h->was_lua_active = false;
    h->awaiting_fault_seq = 0U;
    h->awaiting_rescue_seq = 0U;

    if (lock_host()) {
        h->sw = sw;
        h->base_switches = h->switches;
        h->base_fallbacks = h->fallbacks;
        h->base_switch_covers = h->switch_covers;
        unlock_host();
    }

    process_pending_cmd_ui(h);
    sync_telemetry_ui(h);
    *state = h;
    return XIAOTAI_OK;
}

static void lua_template_update(void *state, const xiaotai_ui_canvas_t *canvas,
                                const xiaotai_ui_layer_t *layer, const xiaotai_ui_scene_t *scene)
{
    (void)canvas;
    (void)layer;
    (void)scene;
    companion_lua_host_t *h = state;
    if (!h || !h->sw) return;
    process_pending_cmd_ui(h);
}

static void lua_template_close(void *state)
{
    companion_lua_host_t *h = state;
    if (!h) return;
    if (h->tick_timer) {
        lv_timer_delete(h->tick_timer);
        h->tick_timer = NULL;
    }
    if (h->manual_cover_obj) {
        lv_obj_delete(h->manual_cover_obj);
        h->manual_cover_obj = NULL;
    }

    ui_switch_t *sw = NULL;
    if (lock_host()) {
        sw = h->sw;
        if (sw) {
            const ui_switch_report_t rep = ui_switch_report(sw);
            h->switches = h->base_switches + rep.switches;
            h->fallbacks = h->base_fallbacks + rep.fallbacks;
            h->switch_covers = h->base_switch_covers + rep.covers;
            if (rep.reason != LUA_UI_OK) h->fault = rep.reason;
            if (rep.last_fallback_ms) h->last_fallback_ms = rep.last_fallback_ms;
            if (rep.message[0]) companion_copy(h->last_msg, sizeof h->last_msg, rep.message);
        }
        h->sw = NULL;
        h->mounted = false;
        h->lua_active = false;
        h->manual_covered = false;
        h->switch_cover = UI_COVER_NONE;
        h->script_name[0] = '\0';
        memset(&h->stats, 0, sizeof h->stats);
        if (h->awaiting_fault_seq > h->done_seq) h->done_seq = h->awaiting_fault_seq;
        if (h->awaiting_rescue_seq > h->done_seq) h->done_seq = h->awaiting_rescue_seq;
        unlock_host();
    }
    notify_cmd_done();
    atomic_store(&s_covered, false);

    if (sw) ui_switch_destroy(sw);
    h->ui_host = NULL;
    h->canvas_root = NULL;
    h->sw_root = NULL;
    h->was_lua_active = false;
    h->awaiting_fault_seq = 0U;
    h->awaiting_rescue_seq = 0U;
}

static const xiaotai_ui_template_t k_lua_template = {
    .name = LUA_HOST_TEMPLATE_NAME,
    .backend = XIAOTAI_UI_BACKEND_LVGL,
    .match = lua_template_match,
    .open = lua_template_open,
    .update = lua_template_update,
    .close = lua_template_close,
};

/* ------------------------------------------------ AT+LUA commands [owner] */

typedef enum {
    AT_WAIT_LOAD = 0,
    AT_WAIT_FAULT,
    AT_WAIT_STOP,
    AT_WAIT_RESCUE,
    AT_WAIT_COVER,
} lua_at_wait_kind_t;

typedef struct {
    uint32_t seq;
    lua_at_wait_kind_t kind;
    char label[24];
} lua_at_wait_t;

static lua_at_wait_t s_at_wait;

static const char *cover_reason_name(ui_cover_t sw_cover, bool manual)
{
    if (manual) return "manual";
    switch (sw_cover) {
    case UI_COVER_CALL: return "call";
    case UI_COVER_SETUP: return "setup";
    case UI_COVER_BINDING: return "binding";
    default: return "none";
    }
}

static bool at_wait_next(void *ctx, const xiaotai_reply_t *reply)
{
    const lua_at_wait_t *w = ctx;
    const int64_t deadline = xiaotai_time_us() + (int64_t)LUA_AT_WAIT_MS * 1000;
    bool done = false;
    for (;;) {
        if (lock_host()) {
            done = (s_host.done_seq >= w->seq);
            unlock_host();
        }
        if (done) break;
        const int64_t rem_us = deadline - xiaotai_time_us();
        if (rem_us <= 0 || !atomic_load(&s_done_sig_ready)) break;
        const uint32_t rem_ms = (uint32_t)((rem_us + 999) / 1000);
        (void)xiaotai_signal_take(&s_done_sig, rem_ms);
    }
    if (!done) {
        (void)xiaotai_at_fail(reply, XIAOTAI_ERR_TIMEOUT, "LUA_UI_TIMEOUT");
        return false;
    }

    bool ok = false, active = false, manual = false;
    ui_cover_t sw_cov = UI_COVER_NONE;
    lua_ui_err_t fault = LUA_UI_OK;
    uint32_t ms = 0U, fallbacks = 0U, covers = 0U;
    if (lock_host()) {
        ok = s_host.last_ok;
        active = s_host.lua_active;
        manual = s_host.manual_covered;
        sw_cov = s_host.switch_cover;
        fault = s_host.fault;
        ms = s_host.last_load_ms;
        fallbacks = s_host.fallbacks;
        covers = s_host.switch_covers + s_host.manual_covers;
        unlock_host();
    }

    switch (w->kind) {
    case AT_WAIT_LOAD:
        xiaotai_at_printf(reply, "+LUA-LOAD: script=%s ok=%u fault=%u fault_name=%s ms=%" PRIu32,
                          w->label, ok ? 1U : 0U, (unsigned)fault, lua_ui_err_name(fault), ms);
        break;
    case AT_WAIT_FAULT:
        xiaotai_at_printf(reply, "+LUA-FAULT: kind=%s fault=%u fault_name=%s fallbacks=%" PRIu32 " active=%u",
                          w->label, (unsigned)fault, lua_ui_err_name(fault), fallbacks, active ? 1U : 0U);
        break;
    case AT_WAIT_STOP:
        xiaotai_at_printf(reply, "+LUA-STOP: active=%u", active ? 1U : 0U);
        break;
    case AT_WAIT_RESCUE:
        xiaotai_at_printf(reply, "+LUA-RESCUE: fallbacks=%" PRIu32 " active=%u fault=%u",
                          fallbacks, active ? 1U : 0U, (unsigned)fault);
        break;
    case AT_WAIT_COVER:
        xiaotai_at_printf(reply, "+LUA-COVER: covered=%u reason=%s covers=%" PRIu32,
                          (manual || sw_cov != UI_COVER_NONE) ? 1U : 0U,
                          cover_reason_name(sw_cov, manual), covers);
        break;
    }
    return false;
}

static xiaotai_err_t queue_ui_cmd(lua_cmd_kind_t cmd, int arg, uint32_t *out_seq)
{
    if (!lock_host()) return XIAOTAI_ERR_INVALID_STATE;
    const uint32_t seq = ++s_host.req_seq;
    s_host.req_cmd = cmd;
    s_host.req_arg = arg;
    s_host.req_pending = true;
    unlock_host();
    if (out_seq) *out_seq = seq;
    return XIAOTAI_OK;
}

static xiaotai_err_t finish_or_stream(const xiaotai_reply_t *reply, lua_at_wait_kind_t kind,
                                      uint32_t seq, const char *label, const char *queued_prefix)
{
    if (xiaotai_at_reply_is_console(reply)) {
        s_at_wait.seq = seq;
        s_at_wait.kind = kind;
        companion_copy(s_at_wait.label, sizeof s_at_wait.label, label ? label : "-");
        const xiaotai_at_stream_t stream = {.next = at_wait_next, .ctx = &s_at_wait};
        return xiaotai_at_stream(reply, &stream);
    }
    xiaotai_at_printf(reply, "+%s: target=%s queued=1 seq=%" PRIu32,
                      queued_prefix, label ? label : "-", seq);
    return XIAOTAI_OK;
}

static xiaotai_err_t at_lua_status(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    (void)argv;
    xiaotai_ui_info_t ui_info = {0};
    const bool has_ui = (xiaotai_ui_inspect(0U, &ui_info) == XIAOTAI_OK);
    const size_t saves = count_saves();

    bool active = false, mounted = false, manual = false;
    ui_cover_t sw_cov = UI_COVER_NONE;
    lua_ui_err_t fault = LUA_UI_OK;
    uint32_t switches = 0U, fallbacks = 0U, covers = 0U, last_ms = 0U, last_fb_ms = 0U;
    lua_ui_stats_t stats = {0};
    char script[24] = {0};
    char msg[192] = {0};
    char log[96] = {0};

    if (lock_host()) {
        active = s_host.lua_active;
        mounted = s_host.mounted;
        manual = s_host.manual_covered;
        sw_cov = s_host.switch_cover;
        fault = s_host.fault;
        switches = s_host.switches;
        fallbacks = s_host.fallbacks;
        covers = s_host.switch_covers + s_host.manual_covers;
        last_ms = s_host.last_load_ms;
        last_fb_ms = s_host.last_fallback_ms;
        stats = s_host.stats;
        companion_copy(script, sizeof script, s_host.script_name);
        companion_copy(msg, sizeof msg, s_host.last_msg);
        companion_copy(log, sizeof log, s_host.last_log);
        unlock_host();
    }

    xiaotai_at_printf(reply,
        "+LUA: active=%u mounted=%u script=%s fault=%u fault_name=%s covered=%u cover_reason=%s "
        "mem=%" PRIu32 " peak=%" PRIu32 " nodes=%" PRIu32 " turns_peak=%" PRIu32 " "
        "switches=%" PRIu32 " fallbacks=%" PRIu32 " covers=%" PRIu32 " last_ms=%" PRIu32 " "
        "last_fb_ms=%" PRIu32 " ui_stack_free=%" PRIu32 " saves=%zu",
        active ? 1U : 0U, mounted ? 1U : 0U, script[0] ? script : "-",
        (unsigned)fault, lua_ui_err_name(fault),
        (manual || sw_cov != UI_COVER_NONE) ? 1U : 0U, cover_reason_name(sw_cov, manual),
        stats.memory, stats.memory_peak, stats.nodes, stats.turns_peak,
        switches, fallbacks, covers, last_ms, last_fb_ms,
        has_ui ? ui_info.stack_free : 0U, saves);

    if (msg[0] || log[0]) {
        char msg_hex[2U * 96U + 1U];
        char log_hex[2U * 96U + 1U];
        char short_msg[96];
        companion_copy(short_msg, sizeof short_msg, msg);
        (void)xiaotai_at_text_encode(short_msg, msg_hex, sizeof msg_hex);
        (void)xiaotai_at_text_encode(log, log_hex, sizeof log_hex);
        xiaotai_at_printf(reply, "+LUA-INFO: msg_hex=%s log_hex=%s", msg_hex, log_hex);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t at_lua_list(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    (void)argv;
    xiaotai_at_printf(reply, "+LUA-LIST: scripts=hello,rig,tour,water");
    return XIAOTAI_OK;
}

static xiaotai_err_t at_lua_load(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    int idx = -1;
    for (size_t i = 0U; i < sizeof k_builtin_scripts / sizeof k_builtin_scripts[0]; ++i) {
        if (strcmp(argv[0], k_builtin_scripts[i].name) == 0) {
            idx = (int)i;
            break;
        }
    }
    if (idx < 0) return xiaotai_at_fail(reply, XIAOTAI_ERR_INVALID_ARG, "UNKNOWN_SCRIPT");

    uint32_t seq = 0U;
    const xiaotai_err_t err = queue_ui_cmd(LUA_CMD_LOAD, idx, &seq);
    if (err != XIAOTAI_OK) return err;
    atomic_store(&s_wanted, true);
    (void)xiaotai_companion_ui_sync();
    return finish_or_stream(reply, AT_WAIT_LOAD, seq, k_builtin_scripts[idx].name, "LUA-LOAD");
}

static xiaotai_err_t at_lua_stop(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    (void)argv;
    const bool was_wanted = atomic_exchange(&s_wanted, false);
    bool mounted = false;
    if (lock_host()) {
        mounted = s_host.mounted;
        unlock_host();
    }
    if (!was_wanted && !mounted) {
        xiaotai_at_printf(reply, "+LUA-STOP: active=0");
        return XIAOTAI_OK;
    }
    uint32_t seq = 0U;
    const xiaotai_err_t err = queue_ui_cmd(LUA_CMD_STOP, 0, &seq);
    if (err != XIAOTAI_OK) return err;
    (void)xiaotai_companion_ui_sync();
    if (!mounted) {
        if (lock_host()) {
            s_host.req_pending = false;
            s_host.done_seq = seq;
            unlock_host();
        }
        xiaotai_at_printf(reply, "+LUA-STOP: active=0");
        return XIAOTAI_OK;
    }
    return finish_or_stream(reply, AT_WAIT_STOP, seq, "stop", "LUA-STOP");
}

static xiaotai_err_t at_lua_rescue(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    (void)argv;
    bool mounted = false;
    uint32_t fallbacks = 0U;
    lua_ui_err_t fault = LUA_UI_OK;
    uint32_t seq = 0U;
    if (lock_host()) {
        mounted = s_host.mounted;
        fallbacks = s_host.fallbacks;
        fault = s_host.fault;
        if (mounted) seq = ++s_host.req_seq;
        unlock_host();
    }
    if (!mounted) {
        atomic_store(&s_wanted, false);
        (void)xiaotai_companion_ui_sync();
        xiaotai_at_printf(reply, "+LUA-RESCUE: fallbacks=%" PRIu32 " active=0 fault=%u",
                          fallbacks, (unsigned)fault);
        return XIAOTAI_OK;
    }
    atomic_store(&s_rescue_seq, seq);
    companion_lua_host_rescue();
    return finish_or_stream(reply, AT_WAIT_RESCUE, seq, "rescue", "LUA-RESCUE");
}

static xiaotai_err_t at_lua_fault(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    int kind = -1;
    for (int i = 0; i < LUA_FAULT_COUNT; ++i) {
        if (strcmp(argv[0], k_fault_scripts[i].name) == 0) {
            kind = i;
            break;
        }
    }
    if (kind < 0) return xiaotai_at_fail(reply, XIAOTAI_ERR_INVALID_ARG, "UNKNOWN_FAULT");

    uint32_t seq = 0U;
    const xiaotai_err_t err = queue_ui_cmd(LUA_CMD_FAULT, kind, &seq);
    if (err != XIAOTAI_OK) return err;
    atomic_store(&s_wanted, true);
    (void)xiaotai_companion_ui_sync();
    return finish_or_stream(reply, AT_WAIT_FAULT, seq, k_fault_scripts[kind].name, "LUA-FAULT");
}

static xiaotai_err_t at_lua_cover(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    bool on = false;
    if (!xiaotai_at_parse_flag(argv[0], &on)) return XIAOTAI_ERR_INVALID_ARG;
    if (!atomic_load(&s_wanted)) return XIAOTAI_ERR_INVALID_STATE;
    uint32_t seq = 0U;
    const xiaotai_err_t err = queue_ui_cmd(LUA_CMD_COVER, on ? 1 : 0, &seq);
    if (err != XIAOTAI_OK) return err;
    return finish_or_stream(reply, AT_WAIT_COVER, seq, on ? "1" : "0", "LUA-COVER");
}

static bool enqueue_lua_key(lua_ui_key_t key, lua_ui_key_event_t ev)
{
    if (key == LUA_UI_KEY_MAIN && ev == LUA_UI_KEY_LONG) {
        companion_lua_host_rescue();
        return true;
    }
    if (!lock_host()) return false;
    if ((uint8_t)(s_host.key_head - s_host.key_tail) >= LUA_KEY_QUEUE_CAP) {
        unlock_host();
        return false;
    }
    s_host.key_q[s_host.key_head % LUA_KEY_QUEUE_CAP] = (lua_key_item_t){.key = key, .ev = ev};
    s_host.key_head = (uint8_t)(s_host.key_head + 1U);
    unlock_host();
    return true;
}

static xiaotai_err_t at_lua_key(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    static const char *const k_keys[] = {"main", "vol_up", "vol_down", "ptt", "call", "aux1", "aux2", NULL};
    static const char *const k_evs[] = {"tap", "double", "long", "press", "release", NULL};
    const int k = xiaotai_at_keyword(argv[0], k_keys);
    const int e = xiaotai_at_keyword(argv[1], k_evs);
    if (k < 0 || e < 0) return XIAOTAI_ERR_INVALID_ARG;
    const bool queued = enqueue_lua_key((lua_ui_key_t)k, (lua_ui_key_event_t)e);
    xiaotai_at_printf(reply, "+LUA-KEY: key=%s ev=%s queued=%u", argv[0], argv[1], queued ? 1U : 0U);
    return queued ? XIAOTAI_OK : XIAOTAI_ERR_BUSY;
}

static xiaotai_err_t at_lua_saves(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    (void)argc;
    (void)argv;
    /* Ensure any pending RAM save is flushed to settings before reporting. */
    if (atomic_load(&s_save_dirty)) lua_saves_flush_owner(NULL);
    char s0[XIAOTAI_SETTING_TEXT_MAX] = {0};
    char s1[XIAOTAI_SETTING_TEXT_MAX] = {0};
    (void)xiaotai_setting_get_text(LUA_SAVE_SLOT0_NAME, s0, sizeof s0);
    (void)xiaotai_setting_get_text(LUA_SAVE_SLOT1_NAME, s1, sizeof s1);
    xiaotai_at_printf(reply, "+LUA-SAVES: count=%zu s0=%s s1=%s",
                      count_saves(), s0[0] ? s0 : "-", s1[0] ? s1 : "-");
    return XIAOTAI_OK;
}

static xiaotai_err_t at_lua_save(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    if (argc == 1 && strcmp(argv[0], "CLEAR") == 0) {
        lua_saves_clear();
        xiaotai_at_printf(reply, "+LUA-SAVE: cleared=1");
        return XIAOTAI_OK;
    }
    if (argc != 2) return XIAOTAI_ERR_INVALID_ARG;
    int32_t v = 0;
    if (!valid_save_key(argv[0]) || !xiaotai_at_parse_i32(argv[1], INT32_MIN, INT32_MAX, &v)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (!lua_saves_put(argv[0], v)) return XIAOTAI_ERR_NO_MEM;
    xiaotai_at_printf(reply, "+LUA-SAVE: key=%s value=%" PRId32 " ok=1", argv[0], v);
    return XIAOTAI_OK;
}

static const xiaotai_at_verb_t k_lua_verbs[] = {
    {.run = at_lua_status},
    {.word = "STATUS", .run = at_lua_status},
    {.word = "LIST", .run = at_lua_list},
    {.word = "LOAD", .min_args = 1, .max_args = 1, .run = at_lua_load, .usage = "<hello|rig|tour|water>"},
    {.word = "STOP", .run = at_lua_stop},
    {.word = "RESCUE", .run = at_lua_rescue},
    {.word = "FAULT", .min_args = 1, .max_args = 1, .run = at_lua_fault, .usage = "<script|steps|mem|time|size>"},
    {.word = "COVER", .min_args = 1, .max_args = 1, .run = at_lua_cover, .usage = "<0|1>"},
    {.word = "KEY", .min_args = 2, .max_args = 2, .run = at_lua_key, .usage = "<key> <tap|double|long|press|release>"},
    {.word = "SAVES", .run = at_lua_saves},
    {.word = "SAVE", .min_args = 1, .max_args = 2, .run = at_lua_save, .usage = "<key> <i32> | CLEAR"},
};

static void on_lua_exited_intent(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    bool keep_wanted = false;
    if (lock_host()) {
        keep_wanted = s_host.req_pending &&
                      (s_host.req_cmd == LUA_CMD_LOAD || s_host.req_cmd == LUA_CMD_FAULT);
        unlock_host();
    }
    if (!keep_wanted) {
        atomic_store(&s_wanted, false);
        (void)xiaotai_companion_ui_sync();
    }
}

/* ----------------------------------------------------- Public L1 bridge */

xiaotai_err_t companion_lua_host_init(void)
{
    if (!init_primitives_once()) {
        return XIAOTAI_ERR_NO_MEM;
    }

    if (lock_saves()) {
        memset(s_saves, 0, sizeof s_saves);
        unlock_saves();
    }
    atomic_store(&s_save_dirty, false);
    atomic_store(&s_save_flush_queued, false);
    atomic_store(&s_wanted, false);
    atomic_store(&s_covered, false);
    atomic_store(&s_rescue_pending, false);
    atomic_store(&s_rescue_seq, 0U);

    static const xiaotai_setting_t slot0 = {
        .name = LUA_SAVE_SLOT0_NAME,
        .key = LUA_SAVE_SLOT0_KEY,
        .kind = XIAOTAI_SETTING_TEXT,
        .default_text = "",
    };
    static const xiaotai_setting_t slot1 = {
        .name = LUA_SAVE_SLOT1_NAME,
        .key = LUA_SAVE_SLOT1_KEY,
        .kind = XIAOTAI_SETTING_TEXT,
        .default_text = "",
    };

    xiaotai_err_t err = xiaotai_setting_register_text(&slot0, LUA_SAVE_SLOT_MAX);
    if (err != XIAOTAI_OK) return err;
    err = xiaotai_setting_register_text(&slot1, LUA_SAVE_SLOT_MAX);
    if (err != XIAOTAI_OK) return err;

    char s0[XIAOTAI_SETTING_TEXT_MAX] = {0};
    char s1[XIAOTAI_SETTING_TEXT_MAX] = {0};
    (void)xiaotai_setting_get_text(LUA_SAVE_SLOT0_NAME, s0, sizeof s0);
    (void)xiaotai_setting_get_text(LUA_SAVE_SLOT1_NAME, s1, sizeof s1);
    if (lock_saves()) {
        parse_saves_locked(s0);
        parse_saves_locked(s1);
        unlock_saves();
    }

    err = xiaotai_intent_handle(COMP_INTENT_LUA_EXITED, on_lua_exited_intent, NULL);
    if (err != XIAOTAI_OK) return err;

    err = xiaotai_at_verbs_register("AT+LUA", k_lua_verbs, sizeof k_lua_verbs / sizeof k_lua_verbs[0]);
    if (err != XIAOTAI_OK) return err;

    XIAOTAI_LOGI(LUA_HOST_TAG, "Lua UI host ready (saves=%zu)", count_saves());
    return XIAOTAI_OK;
}

xiaotai_err_t companion_lua_host_register_template(void)
{
    return xiaotai_ui_template_register(&k_lua_template);
}

bool companion_lua_host_active(void) { return atomic_load(&s_wanted); }

bool companion_lua_host_is_covered(void) { return atomic_load(&s_covered); }

bool companion_lua_host_project_if_active(void *state)
{
    companion_ui_state_t *st = state;
    if (!st || !atomic_load(&s_wanted)) return false;
    st->active_page = (uint8_t)XIAOTAI_COMPANION_PAGE_AUTO;
    xiaotai_view_t view = {0};
    view.display = st->cfg.display;
    view.layer = (uint8_t)XIAOTAI_LAYER_PAGE;
    view.kind = XIAOTAI_VIEW_CUSTOM;
    view.id = LUA_HOST_VIEW_ID;
    view.custom = LUA_HOST_TEMPLATE_NAME;
    view.title = "Lua UI";
    view.flags = XIAOTAI_VIEW_MAY_SLEEP | XIAOTAI_VIEW_TIME;
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
#if COMPANION_PHONE
    if (st->snap.call.state == XIAOTAI_UI_CALL_RINGING && companion_lua_host_is_covered()) {
        companion_project_call(st, true);
    } else
#endif
    {
        companion_project_confirm_overlay(st);
    }
    return true;
}

static bool map_key_id(uint8_t key, lua_ui_key_t *out)
{
    switch (key) {
    case XIAOTAI_KEY_ID_MAIN: *out = LUA_UI_KEY_MAIN; return true;
    case XIAOTAI_KEY_ID_VOL_UP: *out = LUA_UI_KEY_VOL_UP; return true;
    case XIAOTAI_KEY_ID_VOL_DOWN: *out = LUA_UI_KEY_VOL_DOWN; return true;
    case XIAOTAI_KEY_ID_PTT: *out = LUA_UI_KEY_PTT; return true;
    case XIAOTAI_KEY_ID_CALL: *out = LUA_UI_KEY_CALL; return true;
    default: return false;
    }
}

static bool map_key_gesture(uint8_t kind, lua_ui_key_event_t *out)
{
    switch (kind) {
    case XIAOTAI_KEY_GESTURE_SHORT: *out = LUA_UI_KEY_TAP; return true;
    case XIAOTAI_KEY_GESTURE_DOUBLE: *out = LUA_UI_KEY_DOUBLE; return true;
    case XIAOTAI_KEY_GESTURE_LONG_700: *out = LUA_UI_KEY_LONG; return true;
    case XIAOTAI_KEY_GESTURE_HOLD_START: *out = LUA_UI_KEY_PRESS; return true;
    case XIAOTAI_KEY_GESTURE_HOLD_END: *out = LUA_UI_KEY_RELEASE; return true;
    default: return false;
    }
}

bool companion_lua_host_dispatch_key(const xiaotai_key_gesture_event_t *ev)
{
    if (!ev || !atomic_load(&s_wanted)) return false;
    /* Main-key long press always rescues back to built-in C UI, even if covered. */
    if (ev->key == XIAOTAI_KEY_ID_MAIN && ev->kind == XIAOTAI_KEY_GESTURE_LONG_700) {
        companion_lua_host_rescue();
        return true;
    }
    /* When covered by fallback/system overlay, let native companion UI handle call/setup keys. */
    if (atomic_load(&s_covered)) return false;

    lua_ui_key_t k = LUA_UI_KEY_MAIN;
    lua_ui_key_event_t e = LUA_UI_KEY_TAP;
    if (!map_key_id(ev->key, &k) || !map_key_gesture(ev->kind, &e)) return false;
    return enqueue_lua_key(k, e);
}

bool companion_lua_host_poll_rescue(void *state, uint32_t raw_keys, uint32_t now_ms)
{
    companion_ui_state_t *st = state;
    if (!st || !atomic_load(&s_wanted) ||
        !(st->cfg.declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) ||
        !(st->cfg.declared_keys & XIAOTAI_LIVE_KEY_CAP_MAIN)) {
        s_rescue_key_down = false;
        s_rescue_key_fired = false;
        return false;
    }
    const bool pressed = (raw_keys & XIAOTAI_LIVE_KEY_PRESSED) != 0U;
    const bool released = (raw_keys & XIAOTAI_LIVE_KEY_RELEASED) != 0U;
    const bool other_down = (raw_keys & (XIAOTAI_LIVE_KEY_VOL_UP_PRESSED |
                                         XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED |
                                         XIAOTAI_LIVE_KEY_PTT_PRESSED |
                                         XIAOTAI_LIVE_KEY_CALL_PRESSED)) != 0U;
    if (!pressed || released || other_down) {
        s_rescue_key_down = false;
        s_rescue_key_fired = false;
        return false;
    }
    if (!s_rescue_key_down) {
        s_rescue_key_down = true;
        s_rescue_key_fired = false;
        s_rescue_down_ms = now_ms;
        return false;
    }
    if (!s_rescue_key_fired && (uint32_t)(now_ms - s_rescue_down_ms) >= XIAOTAI_KEY_LONG_MS) {
        s_rescue_key_fired = true;
        companion_lua_host_rescue();
        (void)xiaotai_key_gesture_consume_busy(
            &st->key_state, xiaotai_key_gesture_filter_keys(st->cfg.declared_keys, raw_keys), now_ms);
        return true;
    }
    return false;
}

void companion_lua_host_rescue(void)
{
    if (!lock_host()) {
        atomic_store(&s_rescue_pending, true);
        return;
    }
    if (s_host.sw) {
        ui_switch_rescue(s_host.sw);
    } else {
        atomic_store(&s_rescue_pending, true);
    }
    unlock_host();
}

void companion_lua_host_reset(void)
{
    atomic_store(&s_wanted, false);
    atomic_store(&s_covered, false);
    atomic_store(&s_rescue_pending, false);
    atomic_store(&s_rescue_seq, 0U);
    atomic_store(&s_save_dirty, false);
    atomic_store(&s_save_flush_queued, false);
    if (atomic_load(&s_lock_ready) && xiaotai_mutex_lock(&s_lock, XIAOTAI_WAIT_FOREVER)) {
        memset(&s_host, 0, sizeof s_host);
        xiaotai_mutex_unlock(&s_lock);
    } else {
        memset(&s_host, 0, sizeof s_host);
    }
    if (atomic_load(&s_save_lock_ready) && xiaotai_mutex_lock(&s_save_lock, XIAOTAI_WAIT_FOREVER)) {
        memset(s_saves, 0, sizeof s_saves);
        xiaotai_mutex_unlock(&s_save_lock);
    } else {
        memset(s_saves, 0, sizeof s_saves);
    }
    s_fb_title = NULL;
    s_fb_detail = NULL;
    s_rescue_key_down = false;
    s_rescue_key_fired = false;
    s_rescue_down_ms = 0U;
}
