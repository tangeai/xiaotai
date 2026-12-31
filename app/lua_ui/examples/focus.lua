-- SPDX-License-Identifier: MIT
-- 专注番茄钟：25 分钟专注 / 5 分钟短休、计时持久化、跨日重置；兼容横竖方屏与触摸/无触摸走框
local WORK_S, REST_S = 25 * 60, 5 * 60
return {
  api = 1, id = "focus", name = "专注番茄钟",
  uses = { states = { "clock.valid", "clock.hour", "clock.minute", "clock.day" } },
  mount = function(ui)
    local d = ui.dp
    local wide = ui.w > ui.h
    local ring_px = math.floor(math.min(ui.w, ui.h) * (wide and 0.50 or 0.36))
    local done = ui.load("fm_done", 0)
    local total = ui.load("fm_all", 0)
    local day = ui.load("fm_day", 0)
    local mode, running, left, mark = "work", false, WORK_S, ui.uptime()

    local function span() return mode == "work" and WORK_S or REST_S end
    local badge = ui.text{ "专注时段", font="bold", color="#9a3412", lines=1 }
    local timer = ui.text{ ui.mmss(left), font={ num=wide and 28 or 36, bold=true }, color="#7c2d12", align="center" }
    local ring = ui.arc{ w=ring_px, h=ring_px, value=1, thick=math.max(8, math.floor(ring_px / 11)), color="#ea580c", track="#fed7aa", round=true }
    local stat = ui.text{ "", color="#9a3412", lines=1 }
    local btn_run_txt = ui.text{ "开始", color="#ffffff", lines=1 }
    local btn_mode_txt = ui.text{ "切短休", color="#7c2d12", lines=1 }

    local function paint(ms)
      local work = mode == "work"
      badge:set{ work and (running and "专注中" or "专注时段") or (running and "短休中" or "短休时段"), color=work and "#9a3412" or "#065f46" }
      timer:set{ ui.mmss(left), color=work and "#7c2d12" or "#064e3b" }
      ring:set{ color=work and "#ea580c" or "#059669", track=work and "#fed7aa" or "#a7f3d0" }
      ring:to{ value=math.max(0, math.min(left / span(), 1)), ms=ms, ease="out" }
      stat:set{ string.format("今日 %d · 累计 %d", done, total) }
      btn_run_txt:set{ running and "暂停" or "开始" }
      btn_mode_txt:set{ work and "切短休" or "切专注" }
    end

    local function finish_round()
      running = false
      if mode == "work" then
        done = done + 1; total = total + 1
        ui.save("fm_done", done); ui.save("fm_all", total)
        ui.chime("done")
        mode = "rest"; left = REST_S
      else
        ui.chime("alert")
        mode = "work"; left = WORK_S
      end
      paint(220)
    end

    local function tick()
      if not running then return end
      local now = ui.uptime()
      local dt = now - mark
      if dt <= 0 then return end
      mark = now
      left = left - dt
      if left <= 0 then left = 0; finish_round() else paint(0) end
    end

    local function toggle()
      running = not running
      mark = ui.uptime()
      ui.chime("tap")
      paint(0)
    end

    local function switch_mode()
      running = false
      mode = mode == "work" and "rest" or "work"
      left = span()
      ui.chime("tap")
      paint(200)
    end

    local function reset_timer()
      running = false; left = span()
      ui.chime("tap")
      paint(180)
    end

    local function today()
      local c = ui.state.clock
      if not c.valid or c.day == day then return end
      if day ~= 0 then done = 0; ui.save("fm_done", 0) end
      day = c.day; ui.save("fm_day", day); paint(0)
    end

    ui.watch("clock.day", today); ui.watch("clock.valid", today)
    ui.every(1000, tick)
    ui.after(0, function() today(); paint(0) end)

    local function btn(lbl, bg, pressed, fn)
      return ui.box{ on_tap=fn, radius="full", bg=bg, pressed={ bg=pressed }, pad={ d(5), d(11), d(5), d(11) }, lbl }
    end

    local clock = ui.text{ ui.bind({ "clock.valid", "clock.hour", "clock.minute" }, function(ok, h, m) return ok and ui.mmss(h * 60 + m) or "--:--" end), font={ num=wide and 18 or 24 }, color="#c2410c" }
    local dial = ui.box{ w=ring_px, h=ring_px, radius="full", pressed={ bg="#ffedd5" }, on_tap=toggle, ring, timer }
    local controls = ui.box{ w="fill", flex="row_wrap", justify="center", items="center", gap=d(6),
      btn(btn_run_txt, "#ea580c", "#c2410c", toggle),
      btn(btn_mode_txt, "#fed7aa", "#fdba74", switch_mode),
      btn(ui.text{ "重置", color="#7c2d12", lines=1 }, "#ffedd5", "#fed7aa", reset_timer) }
    local panel = ui.box{ w=wide and 1 or "fill", grow=wide and 1 or 0, flex="column", justify="center", items="center", gap=d(6), clock, badge, stat, controls }

    return ui.box{ w="fill", h="fill", bg={ "#fff7ed", "#ffedd5" }, pad=d(8), flex=wide and "row" or "column", justify="evenly", items="center", gap=d(8), dial, panel }
  end,
}
