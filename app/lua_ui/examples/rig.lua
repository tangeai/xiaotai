-- SPDX-License-Identifier: MIT
-- 骨架组示例：头转动时，眼睛、耳朵、刘海一起走；耳朵和刘海各自慢半拍
return {
  api = 1, id = "rig", name = "会歪头的小家伙",
  uses = {},
  mount = function(ui)
    local k = ui.h / 240
    local function px(n) return math.floor(n * k + 0.5) end
    local function ear(x, flip)
      return ui.shape{ x=px(x), y=px(-4), w=px(44), h=px(56), view={44,56}, d="M4 54C-2 22 6 4 22 2C38 4 46 22 40 54Z", fill="#f59e0b", pivot={ 0.5, 1 }, rotate=flip * 14,
        anim={ rotate=flip * 22, ms=1100, back=true, loop=true, ease="in_out", delay=140 } }
    end
    local function eye(x)
      return ui.shape{ x=px(x), y=px(66), w=px(16), h=px(22), view={16,22}, d="M8 0C13 0 16 5 16 11C16 17 13 22 8 22C3 22 0 17 0 11C0 5 3 0 8 0Z", fill="#3b1d0a", pivot={ 0.5, 0.5 } }
    end
    local left, right = eye(42), eye(92)
    local head = ui.rig{ w=px(150), h=px(140), pivot={ 0.5, 0.95 },
      ear(4, -1), ear(102, 1),
      ui.shape{ w=px(150), h=px(140), view={150,140}, d="M75 18C120 18 146 46 146 82C146 116 118 136 75 136C32 136 4 116 4 82C4 46 30 18 75 18Z", fill="#fbbf24" },
      left, right,
      ui.shape{ x=px(60), y=px(94), w=px(30), h=px(16), view={30,16}, d="M3 3C8 14 22 14 27 3", stroke="#3b1d0a", thick=4 },
      ui.rig{ x=px(50), y=px(8), w=px(50), h=px(34), pivot={ 0.5, 0 }, anim={ rotate=-9, from={ rotate=9 }, ms=1300, back=true, loop=true, ease="in_out", delay=90 },
        ui.shape{ w=px(50), h=px(34), view={50,34}, d="M2 4C14 -2 36 -2 48 4C44 20 38 28 34 32C32 22 28 18 25 30C20 20 16 20 14 30C8 22 4 14 2 4Z", fill="#b45309" } },
    }
    head = head
    ui.every(2600, function() for _, e in ipairs{ left, right } do e:to{ scale_y=0.1, ms=90, back=true, ease="in_out" } end end)
    local body = ui.box{ w="fill", h="fill", bg="#fef3c7", flex="column", justify="center", items="center", head }
    ui.after(60, function() head:to{ rotate=8, from={ rotate=-8 }, ms=1300, back=true, loop=true, ease="in_out" } end)
    return body
  end,
}
