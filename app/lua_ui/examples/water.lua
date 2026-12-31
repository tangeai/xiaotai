-- SPDX-License-Identifier: MIT
-- 喝水打卡：存档恢复、跨日清零、每秒刷新的倒计时；有触摸点圆环，没触摸按主键
local GOAL, REST = 8, 45 * 60 -- 一天几杯；隔多少秒提醒下一杯
local drink, undo
return {
  api = 1, id = "water", name = "喝水打卡",
  uses = { states = { "clock.valid", "clock.hour", "clock.minute", "clock.day" } },
  mount = function(ui)
    local d = ui.dp
    local cups, day, last, told = ui.load("cups", 0), ui.load("day", 0), ui.uptime(), false
    local count = ui.text{ "0", font={ num=d(40), bold=true }, color="#0c4a6e", align="center" }
    local ring = ui.arc{ w=d(112), h=d(112), value=0, thick=d(12), color="#0284c7", track="#bae6fd", round=true }
    local hint = ui.text{ "", color="#0c4a6e", w="92%", lines=1, text_align="center" }

    -- 剩多久一律拿开机秒数相减，不数定时器来了几次：被来电盖住时定时器是停的
    local function tick()
      local left = REST - (ui.uptime() - last)
      if cups >= GOAL then hint:set{ "今天喝够了" }
      elseif left > 0 then hint:set{ "下一杯 " .. ui.mmss(left) }
      else
        hint:set{ "该喝水了" }
        if not told then told = true ui.chime("alert") end -- 静音或没有喇叭时也看得见上面那句
      end
    end
    local function show(ms)
      count:set{ tostring(cups) }
      ring:to{ value=math.min(cups / GOAL, 1), ms=ms, ease="out" }
      tick()
    end
    local function change(n)
      if cups + n < 0 or cups + n > 99 then return end
      cups = cups + n; ui.save("cups", cups)
      if n > 0 then last, told = ui.uptime(), false ui.chime(cups == GOAL and "done" or "tap") end
      show(300)
    end
    drink = function() change(1) end
    undo = function() change(-1) end

    -- 没校过时就先记着，不清零；第一次知道日期时，只认下今天
    local function today()
      local now = ui.state.clock
      if not now.valid or now.day == day then return end
      if day ~= 0 then cups = 0 ui.save("cups", 0) end
      day = now.day; ui.save("day", day); show(0)
    end
    ui.watch("clock.day", today); ui.watch("clock.valid", today)
    ui.every(1000, tick)
    ui.after(0, function() today() show(0) end)

    return ui.box{ w="fill", h="fill", bg={ "#f0f9ff", "#e0f2fe" }, flex="column", justify="center", items="center", gap=d(8),
      ui.text{ ui.bind({ "clock.valid", "clock.hour", "clock.minute" }, function(ok, h, m) return ok and ui.mmss(h * 60 + m) or "--:--" end), font={ num=d(20) }, color="#0369a1" },
      ui.box{ w=d(112), h=d(112), radius="full", pressed={ bg="#e0f2fe" }, on_tap=drink, ring, count },
      hint,
      ui.touch and ui.box{ on_tap=undo, radius="full", bg="#bae6fd", pressed={ bg="#7dd3fc" }, pad={ d(6), d(18), d(6), d(18) }, ui.text{ "撤回一杯", color="#0c4a6e" } }
        or ui.keys.main and ui.text{ "主键记一杯，双击撤回", color="#0369a1" } }
  end,
  key = function(ui, key, event)
    if key ~= "main" then return end
    if event == "tap" then drink() return true elseif event == "double" then undo() return true end
  end,
}
