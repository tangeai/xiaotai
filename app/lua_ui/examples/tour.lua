-- SPDX-License-Identifier: MIT
-- 自检页：把每种节点和属性都用一遍，专门用来看运行时画得对不对
return {
  api = 1, id = "tour", name = "能力一览",
  uses = { states = { "contacts", "members", "call.state", "volume_percent" }, actions = { "dial", "set_output", "hangup" } },
  mount = function(ui)
    local d = ui.dp
    local cat = { "..#....#..", ".#o#..#o#.", ".#oo##oo#.", "#oooooooo#", "#o#oooo#o#", "#oooooooo#", "#ooo##ooo#", ".#oooooo#.", "..######.." }
    local blink = { "..#....#..", ".#o#..#o#.", ".#oo##oo#.", "#oooooooo#", "#oooooooo#", "#o#oooo#o#", "#ooo##ooo#", ".#oooooo#.", "..######.." }
    local icons = {}
    for _, n in ipairs{ "mic","mic_off","call","hangup","video","volume","mute","user","users","home","wifi","wifi_off","check","close","plus","back","next","play","pause","stop","heart","star","bell","moon","sun","chat","settings","dots" } do
      icons[#icons + 1] = ui.icon{ n, size=d(24), color="#1f2937" }
    end
    return ui.box{ w="fill", h="fill", bg="#f8fafc", pad=d(8), flex="column", gap=d(6),
      ui.box{ w="fill", h="fit", flex="row_wrap", gap=d(6), icons },
      ui.box{ w="fill", h=d(64), flex="row", gap=d(10), items="center",
        ui.sprite{ px=d(5), pal={ ["#"]="#1f2937", o="#fb923c" }, frames={ cat, cat, cat, blink }, fps=4 },
        ui.arc{ w=d(56), h=d(56), from=-120, to=120, value=0.7, thick=d(7), color="#0ea5e9", track="#e2e8f0", round=true },
        ui.shape{ w=d(60), h=d(40), view={60,40}, d="M0 30C10 5 20 5 30 20C40 35 50 30 60 8V40H0Z", fill="#22c55e", anim={ dx=d(8), ms=900, back=true, loop=true } },
        ui.shape{ w=d(44), h=d(44), view={24,24}, d="O12 12 9 M8 10V10.1 M16 10V10.1 M8 15C10 17.5 14 17.5 16 15", stroke="#a21caf", thick=1.6, rotate=20 },
        ui.line{ w=d(50), h=d(40), points={ 2,d(30), d(14),d(6), d(26),d(26), d(44),d(4) }, thick=d(3), color="#ef4444", round=true } },
      ui.box{ w="fill", flex="row", gap=d(8), items="center",
        ui.box{ w=d(46), h=d(40), radius=d(10), bg={ "#f97316", "#facc15", "#22c55e", dir="h" } },
        ui.box{ w=d(46), h=d(40), radius=d(10), bg="#ffffff", shadow={ size=d(10), opa=0.25, y=d(3) }, border={ width=1, color="#e2e8f0" } },
        ui.box{ w=d(30), h=d(30), bg="#6366f1", rotate=45, radius=d(4) },
        ui.text{ "09:41", font={ num=d(32), bold=true }, color="#0f172a" },
        ui.text{ "粗体字", font="bold", color="#be123c" } },
      ui.text{ "很长的一句话会在两行之后变成省略号，这样就不会把下面的内容顶出屏幕，也不会盖住按钮，看着整整齐齐没有意外。", lines=2, w="fill", color="#334155" },
    }
  end,
}
