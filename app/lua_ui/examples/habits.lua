-- SPDX-License-Identifier: MIT
-- 日常打卡：多页打卡清单与统计、位掩码持久化、跨日清零；兼容横竖方屏与触摸/无触摸走框
local ITEMS = { "晨间拉伸", "阅读 20 分", "户外散步", "早睡复盘" }
local BITS = { 1, 2, 4, 8 }
local ALL_MASK = 15
return {
  api = 1, id = "habits", name = "日常打卡",
  uses = { states = { "clock.valid", "clock.day" } },
  mount = function(ui)
    local d = ui.dp
    local mask = ui.load("hb_mask", 0)
    local days = ui.load("hb_days", 0)
    local day = ui.load("hb_day", 0)
    local done_raw = ui.load("hb_done", 0)
    if mask < 0 or mask > ALL_MASK then mask = 0 end
    if days < 0 then days = 0 end
    if day < 0 then day = 0 end
    local done_today = done_raw == 1 or mask == ALL_MASK
    if done_today and done_raw ~= 1 then ui.save("hb_done", 1) end
    local pages, refresh_list, refresh_stats

    local function has_bit(m, i)
      return (m & BITS[i]) ~= 0
    end
    local function count_done(m)
      local c = 0
      for i = 1, #ITEMS do if has_bit(m, i) then c = c + 1 end end
      return c
    end
    local function toggle_item(i)
      local bit = BITS[i]
      mask = has_bit(mask, i) and (mask - bit) or (mask + bit)
      ui.save("hb_mask", mask)
      if not done_today and mask == ALL_MASK then
        done_today = true; ui.save("hb_done", 1)
        days = days + 1; ui.save("hb_days", days); ui.chime("done")
      else
        ui.chime("tap")
      end
      if refresh_list then refresh_list() end
      if refresh_stats then refresh_stats() end
    end
    local function reset_today()
      mask = 0; ui.save("hb_mask", 0); ui.chime("tap")
      if refresh_list then refresh_list() end
      if refresh_stats then refresh_stats() end
    end

    pages = ui.pages{ start="list",
      list = function()
        refresh_stats = nil
        local badge = ui.text{ "0/4", font={ num=ui.large and 24 or 18, bold=true }, color="#0f766e" }
        local cards, checks, labels = {}, {}, {}
        for i = 1, #ITEMS do
          local idx = i
          local ck = ui.icon{ "check", size=ui.large and 22 or 16, color="#94a3b8" }
          local lb = ui.text{ ITEMS[i], color="#1e293b", grow=1, w=1, lines=1 }
          local row = ui.box{ w="fill", radius=d(8), bg="#ffffff", pressed={ bg="#e2e8f0" }, pad={ d(6), d(10), d(6), d(10) },
            border={ width=1, color="#cbd5e1" }, flex="row", items="center", gap=d(8), on_tap=function() toggle_item(idx) end, ck, lb }
          cards[i], checks[i], labels[i] = row, ck, lb
        end
        refresh_list = function()
          local c = count_done(mask)
          badge:set{ string.format("%d/%d", c, #ITEMS) }
          for i = 1, #ITEMS do
            local on = has_bit(mask, i)
            cards[i]:set{ bg=on and "#ccfbf1" or "#ffffff", border={ width=1, color=on and "#14b8a6" or "#cbd5e1" } }
            checks[i]:set{ color=on and "#0f766e" or "#cbd5e1" }
            labels[i]:set{ color=on and "#115e59" or "#1e293b" }
          end
        end
        ui.after(0, refresh_list)
        local top = ui.box{ w="fill", flex="row", justify="between", items="center",
          ui.text{ "日常打卡", font="bold", color="#0f172a", lines=1 },
          ui.box{ flex="row", items="center", gap=d(6), badge,
            ui.box{ on_tap=function() ui.chime("tap"); pages:go("stats", "left", 180) end, radius="full", bg="#0f766e", pressed={ bg="#115e59" },
              pad={ d(4), d(10), d(4), d(10) }, ui.text{ "统计", color="#ffffff", lines=1 } } } }
        return ui.box{ w="fill", h="fill", bg={ "#f0fdfa", "#e2e8f0" }, pad=d(8), flex="column", gap=d(6), top,
          ui.box{ w="fill", grow=1, h=1, flex="column", scroll="y", gap=d(5), cards } }
      end,
      stats = function()
        refresh_list = nil
        local ring_px = math.floor(math.min(ui.w, ui.h) * 0.36)
        local ring = ui.arc{ w=ring_px, h=ring_px, value=0, thick=math.max(8, math.floor(ring_px / 10)), color="#0d9488", track="#cbd5e1", round=true }
        local pct = ui.text{ "0%", font={ num=ui.large and 28 or 22, bold=true }, color="#0f766e", align="center" }
        local summary = ui.text{ "", color="#0f172a", lines=1 }
        local streak = ui.text{ "", color="#475569", lines=1 }
        refresh_stats = function()
          local c = count_done(mask)
          ring:to{ value=c / #ITEMS, ms=180, ease="out" }
          pct:set{ string.format("%d%%", math.floor(c * 100 / #ITEMS)) }
          summary:set{ string.format("今日已完成 %d / %d", c, #ITEMS) }
          streak:set{ string.format("累计达标 %d 天", days) }
        end
        ui.after(0, refresh_stats)
        return ui.box{ w="fill", h="fill", bg={ "#f0fdfa", "#ccfbf1" }, pad=d(8), flex="column", justify="evenly", items="center",
          ui.box{ w=ring_px, h=ring_px, ring, pct },
          summary, streak,
          ui.box{ flex="row", gap=d(10),
            ui.box{ on_tap=reset_today, radius="full", bg="#e2e8f0", pressed={ bg="#cbd5e1" }, pad={ d(5), d(12), d(5), d(12) }, ui.text{ "重置今日", color="#334155", lines=1 } },
            ui.box{ on_tap=function() ui.chime("tap"); pages:go("list", "right", 180) end, radius="full", bg="#0f766e", pressed={ bg="#115e59" }, pad={ d(5), d(14), d(5), d(14) }, ui.text{ "返回", color="#ffffff", lines=1 } } } }
      end,
    }

    local function today()
      local c = ui.state.clock
      if not c.valid or c.day == day then return end
      if day ~= 0 then
        mask = 0; ui.save("hb_mask", 0)
        done_today = false; ui.save("hb_done", 0)
      end
      day = c.day; ui.save("hb_day", day)
      if refresh_list then refresh_list() end
      if refresh_stats then refresh_stats() end
    end
    ui.watch("clock.day", today); ui.watch("clock.valid", today)
    ui.after(0, today)
    return pages
  end,
}
