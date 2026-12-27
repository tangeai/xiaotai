-- SPDX-License-Identifier: MIT
-- 最小范本：一个会呼吸的圆跟着状态换字和颜色；来电、通话、绑定时换页，按钮随状态变化
local pages
return {
  api = 1, id = "hello", name = "你好",
  uses = {
    states  = { "revision", "call.state", "call.peer", "call.talking_s", "call.end_reason", "ai.state", "ptt", "ai_text", "online", "muted",
                "provisioning", "setup_name", "setup_address", "binding.state", "binding.code", "room.state", "room_code", "room_members", "talker" },
    actions = { "answer", "reject", "hangup", "ai_start", "ai_submit", "ai_stop", "room_talk", "room_listen", "room_leave", "set_output", "bind_confirm", "bind_retry", "bind_cancel" },
  },
  mount = function(ui)
    local d = ui.dp
    local ended = { local_reject="已拒绝", local_hangup="通话已结束", peer_cancel="对方已取消", peer_reject="对方已拒绝", peer_hangup="对方已挂断",
      ring_timeout="没有接听", answer_timeout="接听超时", handover_failed="没能接通", cloud_failed="服务连接失败", media_failed="声音连接失败", busy_reject="对方正忙" }
    local setup = { waiting="等待手机连接", connecting="正在连接网络", rejected="密码不对，请重试", saving="正在保存", save_failed="保存失败，正在重试", done="已连上，即将重启" }

    local function round(icon, color, dark, action, note)
      return ui.box{ flex="column", items="center", gap=d(4),
        ui.box{ w=d(60), h=d(60), radius="full", bg=color, pressed={ bg=dark }, on_tap=action, ui.icon{ icon, size=d(30), color="#ffffff", align="center" } },
        ui.text{ note, color="#cbd5e1" } }
    end

    local function pill(words, action, hidden, color)
      return ui.box{ hidden=hidden, on_tap=action, radius="full", bg=color or "#7c2d12", pad={ d(6), d(18), d(6), d(18) }, ui.text{ words, color="#ffffff" } }
    end

    -- 主页一句话：按重要程度挑一条。第 1 版 Lua 接口暂未开放 AI 在听、在想还是在说，只拿得到接通没有、字幕变没变；
    -- 「想一想」只在用户自己刚点过「说完了」时写（asked）。ptt 只管多人对讲，和 AI 说话时一直是 false
    local function line(net, online, room, talker, ai, ptt, asked, text, reason, muted)
      if net ~= "off" then return setup[net] end
      if not online then return "还没连上网" end
      if room == "active" then return ptt and "你在说话，松开结束" or talker ~= "" and talker .. "在说话" or "多人对讲中，按住说话" end
      if ai == "connecting" then return "正在接通" end
      if ai == "active" then return asked and "想一想" or text ~= "" and text or "说吧" end
      if ended[reason] then return ended[reason] end
      return muted and "扬声器已静音，点一下和我说话" or "点一下，和我说话"
    end

    pages = ui.pages{ start="home",
      home = function()
        local words = ui.text{ "", color="#7c2d12", text_align="center", w="86%", page_ms=2500, lines=3 }
        local asked, late = false
        local ball = ui.box{ w=d(84), h=d(84), radius="full", on_tap=function() if ui.state.ai.state == "idle" and ui.state.room.state ~= "active" then ui.post("ai_start") end end,
          bg=ui.bind({ "ai.state", "ptt", "room.state" }, function(ai, ptt, room) return room == "active" and ptt and "#0284c7" or room == "active" and "#0d9488" or ai == "active" and "#f97316" or "#fb923c" end),
          -- 对讲时按住说话；松手、滑出、来电盖住时都会收到 on_release
          on_press=function() if ui.state.room.state == "active" then ui.post("room_talk") end end, on_release=function() if ui.state.room.state == "active" then ui.post("room_listen") end end,
          anim={ dy=d(-6), ms=1400, ease="in_out", back=true, loop=true } }
        local function refresh()
          local s = ui.state
          words:set{ line(s.provisioning, s.online, s.room.state, s.talker, s.ai.state, s.ptt, asked, s.ai_text, s.call.end_reason, s.muted) }
        end
        local function answered() asked = false if late then late:stop() late = nil end refresh() end
        local function submit() -- 字幕会留到下一句来才换；万一没有下一句，8 秒后也收起「想一想」
          if ui.post("ai_submit") then answered() asked = true late = ui.after(8000, answered) refresh() end
        end
        ui.watch("ai_text", answered) ui.watch("ai.state", answered)
        ui.watch("revision", refresh)
        ui.after(0, refresh)
        return ui.box{ w="fill", h="fill", bg={ "#fff7ed", "#fed7aa" }, flex="column", justify="center", items="center", gap=d(12), ball, words,
          -- 接通后「说完了」和「结束」一直都在；还在接通时也能结束
          ui.box{ flex="row", gap=d(12), hidden=ui.bind("ai.state", { connecting=false, active=false, _=true }),
            pill("说完了", submit, ui.bind("ai.state", function(st) return st ~= "active" end)), pill("结束", "ai_stop", false, "#991b1b") },
          pill("退出对讲", "room_leave", ui.bind("room.state", function(r) return r ~= "active" end)),
          pill("恢复声音", function(ui) ui.post("set_output", { muted=false }) end, ui.bind("muted", function(m) return not m end)) }
      end,
      bind = function() -- 声明了 binding.code 就要把绑定的每一步都画出来；不想画就别声明，内置页会接管
        local body = ui.box{ w="fill", flex="column", items="center", gap=d(10) }
        local function rebuild(now)
          body:clear(); local function say(t) body:add(ui.text{ t, color="#7c2d12", text_align="center", w="92%" }) end
          if now == "waiting" then
            say("打开 https://xiaotai.chat\n首次使用先注册，已有账号直接登录\n选择「添加设备」，输入下方验证码")
            body:add(ui.text{ ui.bind("binding.code"), font={ num=d(48), bold=true }, color="#7c2d12", letter_gap=d(4) })
          elseif now == "pending_confirm" then
            say("手机上已经提交，是你在绑定吗？"); body:add(ui.box{ flex="row", gap=d(16), pill("是我，绑定", "bind_confirm"), pill("不是我", "bind_cancel", false, "#991b1b") })
          elseif now == "saving" then say("正在保存")
          else say("没有绑定成功"); body:add(pill("再试一次", "bind_retry")) end
        end
        ui.watch("binding.state", rebuild); ui.after(0, function() rebuild(ui.state.binding.state) end)
        return ui.box{ w="fill", h="fill", bg={ "#fff7ed", "#fed7aa" }, flex="column", justify="center", items="center", body }
      end,
      call = function()
        local buttons = ui.box{ flex="row", gap=d(48) }
        local function rebuild(now)
          buttons:clear()
          if now == "ringing" then buttons:add(round("hangup", "#dc2626", "#991b1b", "reject", "拒绝")); buttons:add(round("call", "#16a34a", "#166534", "answer", "接听"))
          else buttons:add(round("hangup", "#dc2626", "#991b1b", "hangup", "挂断")) end
        end
        ui.watch("call.state", function(now) if now ~= "idle" then rebuild(now) end end)
        ui.after(0, function() rebuild(ui.state.call.state) end)
        return ui.box{ w="fill", h="fill", bg="#0f172a", flex="column", justify="evenly", items="center",
          ui.text{ ui.bind("call.peer"), font="bold", color="#ffffff" },
          ui.text{ ui.bind("call.state", { ringing="来电", dialing="正在呼叫", answering="正在接听", connecting="正在接通", talking="通话中", _="" }), color="#cbd5e1" },
          ui.text{ ui.bind("call.talking_s", ui.mmss), font={ num=d(36) }, color="#ffffff", hidden=ui.bind("call.state", function(s) return s ~= "talking" end) },
          buttons }
      end,
    }
    local function route()
      local s, to = ui.state, "home"
      if s.call.state ~= "idle" then to = "call" elseif s.provisioning == "off" and s.binding.state ~= "unbound" and s.binding.state ~= "bound" then to = "bind" end
      if pages.now ~= to then pages:go(to, "up", 250) end
    end
    ui.watch("call.state", route); ui.watch("binding.state", route); ui.watch("provisioning", route)
    return pages
  end,
}
