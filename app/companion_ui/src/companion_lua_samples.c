// SPDX-License-Identifier: MIT
/* Built-in Lua UI sample scripts and controlled fault probes for AT+LUA.
 * Compiled ONLY when XIAOTAI_ENABLE_LUA_UI is enabled. */
#include "companion_lua_internal.h"

#include <string.h>

/* Split >4 KB sample to avoid ISO C99/C11 overlength string literal warnings. */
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
    "    if event == \"tap\" then drink() return true elseif event == \"double\" then undo() return true end\n"
    "  end,\n"
    "}\n";

static const companion_lua_sample_t k_builtin_scripts[] = {
    {"hello", "hello.lua", k_script_hello_part1, k_script_hello_part2},
    {"rig", "rig.lua", k_script_rig, NULL},
    {"tour", "tour.lua", k_script_tour, NULL},
    {"water", "water.lua", k_script_water, NULL},
};

static const struct {
    const char *name;
    const char *source;
} k_fault_scripts[COMPANION_LUA_FAULT_COUNT] = {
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
     "    local x = 0.5\n"
     "    while true do\n"
     "      x = math.sin(x) + math.cos(x) + math.sqrt(math.abs(x) + 1.0)\n"
     "    end\n"
     "  end)\n"
     "  return ui.box{ w=\"fill\", h=\"fill\" }\n"
     "end }\n"},
    {"size", "return {}"},
};

int companion_lua_find_sample(const char *name)
{
    if (!name) return -1;
    for (size_t i = 0U; i < sizeof k_builtin_scripts / sizeof k_builtin_scripts[0]; ++i) {
        if (strcmp(name, k_builtin_scripts[i].name) == 0) return (int)i;
    }
    return -1;
}

const companion_lua_sample_t *companion_lua_sample_at(int idx)
{
    if (idx < 0 || (size_t)idx >= sizeof k_builtin_scripts / sizeof k_builtin_scripts[0]) return NULL;
    return &k_builtin_scripts[idx];
}

int companion_lua_find_fault(const char *name)
{
    if (!name) return -1;
    for (int i = 0; i < COMPANION_LUA_FAULT_COUNT; ++i) {
        if (strcmp(name, k_fault_scripts[i].name) == 0) return i;
    }
    return -1;
}

const char *companion_lua_fault_name(int kind)
{
    if (kind < 0 || kind >= COMPANION_LUA_FAULT_COUNT) return NULL;
    return k_fault_scripts[kind].name;
}

const char *companion_lua_fault_source(int kind)
{
    if (kind < 0 || kind >= COMPANION_LUA_FAULT_COUNT) return NULL;
    return k_fault_scripts[kind].source;
}
