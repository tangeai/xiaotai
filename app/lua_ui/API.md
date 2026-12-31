<!-- SPDX-License-Identifier: MIT -->
# 小钛 Lua 界面接口 · 第 1 版（api = 1）

一个 `.lua` 文件就是一套界面，要存成 UTF-8（带不带 BOM 都行，别的编码会被拒绝）。脚本**描述**页面、**绑定**状态、**响应**触摸和按键；动画交给 LVGL，脚本不逐帧画。
状态名和动作名与 `ui_contract.h` 的字段名、枚举名一致（小写），不另起一套叫法。

## 一分钟上手

```lua
return {
  api  = 1,
  id   = "hello",                       -- 小写英文、数字、下划线
  name = "你好",
  uses = {                              -- 用到的都要先列出来；写错名字，加载时就拒绝
    states  = { "call.state", "call.peer", "ai_text" },
    actions = { "answer", "reject" },
  },

  mount = function(ui)                  -- 搭页面，返回最外层节点；忘写 return 会报错。这块屏不想支持就 return false
    return ui.box{ w="fill", h="fill", bg="#fff7ed", flex="column", justify="center", items="center", gap=12,
      ui.text{ ui.bind("call.peer"), font="bold", color="#3b1d0a" },
      ui.box{ w=64, h=64, radius="full", bg="#16a34a", on_tap="answer",
        pressed={ bg="#15803d" },
        ui.icon{ "call", color="#fff" } },
    }
  end,

  update = function(ui, s, old) end,    -- 可选：状态变化时调用；old 第一次是 nil
  key    = function(ui, key, event) end -- 可选：没有触摸的板用
}
```

出图：在桌面预览里打开脚本；主机测试见 README.md。

## 节点

| 写法 | 用途 | 专有属性 |
|---|---|---|
| `ui.box{...}` | 容器、色块、按钮、圆 | 见布局与外观 |
| `ui.text{"文字", ...}` | 文字 | `font` `color` `text_align`(left/center/right) `line_gap` `letter_gap` `lines`(最多几行，1~20；同时写了 `pad` 时内边距也算在这个高度里，`lines=3, pad=8` 只看得到两行，要三行就把 `pad` 写在外面那层盒子上) `page_ms`(超出时每隔多久自动翻页，不写就省略号) `scroll=true`(单行跑马灯) |
| `ui.icon{"call", ...}` | 内置图标，名单见下 | `size`(8~200，默认是正文字号的 1.5 倍) `color` |
| `ui.image{"名字", ...}` | 图片，脚本同目录 `名字.png`，正式包里是资源 | `tint` `tint_opa` |
| `ui.sprite{...}` | 像素画，用字符写 | `px`(放大整数倍) `pal={["#"]="#222", o="#f80"}`，数组部分每项一行；`.` 和空格透明。多帧写 `frames={ {行...}, {行...} }`（最多 32 帧），`fps=8` 自动循环，或用 `frame` 属性、动画自己控制 |
| `ui.shape{...}` | 矢量图形，SVG 路径子集 `M L H V C Q Z`（大小写都行），另加整圆 `O cx cy r` | `d="M..."` `view={宽,高}` `fill` `stroke` `thick`。加载时栅格化一次，之后当图片移动、旋转、缩放都很便宜 |
| `ui.arc{...}` | 圆弧、进度环 | `from` `to`(度，0 在 12 点，顺时针) `value`(0~1) `thick` `color` `track`(底轨颜色) `round` |
| `ui.line{...}` | 折线 | `points={x1,y1,x2,y2,...}` `thick` `color` `round` `dash={线,空}`(只对横线和竖线有效，斜线照画实线，也不报错) |
| `ui.rig{...}` | 骨架组，见「骨架组」 | `pivot` `rotate` `scale` |
| `ui.clip{"包名", ...}` | 连续帧片段，见「片段」 | `play` `loop` |
| `ui.pages{...}` | 多页，同一时刻只有一页活着 | `start="home"`，其余每个键是一个**函数**，返回该页节点 |

图标名：`mic mic_off call hangup video volume mute user users home wifi wifi_off check close plus back next up down play pause stop heart star bell moon sun chat settings dots`。

数组部分放子节点（`false`/`nil` 会跳过，可写 `cond and ui.box{}`）。节点既是描述也是句柄：先存进局部变量，挂上之后就能 `:set{}`。

```lua
local n = ui.text{ "0" }
n:set{ "1", color="#f00" }     -- 改任意属性
n:add(ui.box{...})             -- 追加子节点
n:clear()                      -- 删光子节点
n:remove()                     -- 删自己；它的动画、定时器、绑定一起清掉
n:show(false)  n:show()        -- 隐藏、显示
n:size()                       -- 返回 宽, 高（布局后的真实像素）
n:at("dx")                     -- 动画属性此刻的值，动画走到一半也能读
```

## 布局

- 尺寸 `w` `h`：数字（像素）、`"50%"`、`"fit"`（包住内容，默认）、`"fill"`（100%）；`min_w max_w min_h max_h`。
- 位置：`x` `y`；`align` = `center top bottom left right top_left top_right bottom_left bottom_right`，此时 `x y` 是偏移。
- 单行字要在弹性布局里占剩余宽度并出省略号：写 `w=1, grow=1, lines=1`。只写 `grow=1` 时宽度下限是整句的长度，不会省略。
- 弹性布局：`flex` = `row column row_wrap column_wrap`；`justify` = `start end center between around evenly`；`items` = `start end center`；`gap`；子节点 `grow=1`；`float=true` 脱离布局。
- `pad`、`margin`：数字，或 `{上,右,下,左}`。
- `hidden=true` 或绑定：隐藏并让出位置。`overflow=true`：子节点画出框外也不裁掉（数字是外扩像素，0~400，最多用在小块上）。小按钮自动补大的可触范围会被父盒子裁掉，父盒子贴着按钮时也要写 `overflow`。
- `scroll` = `"x"`、`"y"`（默认不滚动）。能滚动的框自己接住手指：在框里拖动只会滚框，不会碰到叠在它后面的按钮；框里的按钮照常能点，点在框的空白处算点到装着它的那一层。`clip=true` 按圆角裁剪子节点（有代价，少用）。

## 外观

- 颜色：`"#rgb"`、`"#rrggbb"` 或整数 `0xrrggbb`。
- `bg`：颜色，或渐变 `{ "#f97316", "#facc15", dir="v" }`（`v` `h`，2~4 个颜色，可加 `stops={0,0.3,1}`）；`bg_opa` 0~1。
- 渐变色带：屏幕是 RGB565，大面积、色差小的渐变会出现一条条色带。超过 12000 像素的 `bg` 渐变运行时会自动加抖动，内存不够时退回普通渐变；仍建议两端颜色拉开一点，或换成纯色。
- `radius`：数字或 `"full"`；画出来最多 900 像素，`ui.arc` 的宽高最多 1800 像素（LVGL 更大的圆会崩，运行时替你封住）。`border={ width=2, color="#000", opa=1, side="bottom" }`。
- `shadow={ size=16, color="#000", opa=0.2, x=0, y=4, spread=0 }`（很费，动画别带着它）。圆角半径加 `size` 超过 200 像素时模糊会自动变薄，半径超过 192 像素就不画阴影。
- `opa` 0~1：整个节点连同子节点一起变淡。
- 变换：`dx dy`（平移，不触发重新布局）、`rotate`（度）、`scale scale_x scale_y`、`pivot={0.5,0.5}`。
  `image icon sprite shape clip` 旋转缩放便宜（边缘会略毛，静止时放回 0 度）；`box text` 旋转缩放要先画到一张中间图，别用在大块区域。
- `rotate` 带正负号，也可以超过一圈：`-16` 读回来就是 `-16`，从 `-16` 到 `16` 走 32 度，从 `0` 到 `360` 转一整圈。不会自动挑最短方向，想走近路就把目标值写近。
- `pressed={...}`：按下时的样子，写外观属性即可。

## 字体（产品规定，运行时会检查）

- `font="body"`（默认）、`font="bold"`：小屏固定 16 px，大屏固定 24 px。
- `font={ num=48 }`、`{ num=48, bold=true }`：放大的数字，只能含 `0-9 : . , / % + - 空格`，写别的会报错。
- `ui.font_px` 是当前正文字号。

### 中文断行（自动）

标点不落行首，开括号不留行尾，最后一行不剩一两个字；同时用于 `lines` 截断和 `page_ms` 翻页。不用自己插换行，想强制换行写 `\n`。

## 绑定状态

任何属性的值都可以换成绑定，状态一变自动更新，值没变不重画：

```lua
ui.text{ ui.bind("call.peer") }
ui.text{ ui.bind("call.state", { ringing="来电", talking="通话中", _="" }) }   -- 查表，_ 是其他
ui.text{ ui.bind("call.talking_s", ui.mmss), font={num=32} }                   -- 函数
ui.box { bg=ui.bind({"room.state","ptt"}, function(st, ptt) return st == "active" and ptt and "#0ea5e9" or "#111" end) }   -- 几个状态一起看
ui.watch("call.state", function(now, old) pages:go(now == "ringing" and "call" or "home") end)
```

### 状态一览（只读；写入会报错）

`volume_percent muted resident online ptt no_memory view_video revision room_members device_count wechat_count provisioning setup_name setup_address room_code talker ai_text ai_emotion`
`ai.state ai.elapsed_s` · `room.state room.elapsed_s` · `view.state view.elapsed_s`
`call.state call.peer call.incoming call.ringing call.video call.talking_s call.end_reason call.second_reason call.busy_rejects call.cloud_connected call.media_ready call.previous_released call.generation`
`binding.state binding.code binding.delivery` · `clock.valid clock.hour clock.minute clock.weekday clock.day`（见「时钟」）· 列表：`contacts` `members`（见下）

- `muted` 是**扬声器静音**，不是麦克风。第 1 版 Lua 接口暂未开放麦克风状态（`mic_muted`）和开关麦克风的动作，界面上不要画「麦克风已关」，也不要自己造。
- 通话和会话的秒数（`call.talking_s` `ai.elapsed_s` `room.elapsed_s` `view.elapsed_s`）每秒会变，但**不涨 `revision`**。要显示计时，直接绑定或 `watch` 这个字段；只看 `revision` 的计时会停住。`uses.states` 里列了它，`update` 也每秒来一次；没列就不会为它来。换一通电话或重连时，秒数会变小。
- `ui.watch` 在值变化时来，挂上那一刻不会补一次；一进页面就要用的值，用 `ui.state` 读。`mount` 里挂的 `watch`，打开后第一次送状态时会各来一次，那次 `old` 是 `nil`。
- **`ptt` 只管多人对讲**：你在对讲里说话时是 `true`。和 AI 说话时它一直是 `false`，别拿它判断 AI「在听」。
- **第 1 版 Lua 接口暂未开放 AI 此刻在听、在想还是在说**（`ai_phase`、`ai_speaker`），见「和 AI 说话怎么显示」。
- 当前状态随时可读：`ui.state.call.state`、`ui.state.ai_text`（同样要先在 `uses.states` 里列出）。
- 开关类是 `true/false`；计数是整数；文字是字符串，没有就是 `""`。
- `*.state` 会话：`idle connecting active ending`。
- `call.state`：`idle ringing dialing answering connecting talking`。
- `call.end_reason`：`none local_reject local_hangup peer_cancel peer_reject peer_hangup ring_timeout answer_timeout handover_failed cloud_failed media_failed busy_reject`。
- `binding.state`：`unbound waiting pending_confirm saving save_failed bound failed`；`binding.delivery`：`not_sent unknown confirmed`。
- `provisioning`：`off waiting connecting rejected saving save_failed done`。
- 在 `update(ui, s, old)` 里写 `s.call.state`、`s.ai_text`。
- `ui.contacts()` 返回 `{ {name=, online=true/false/nil}, ... }`（`nil` 是未知），`ui.members()` 返回 `{ {name=, speaking=}, ... }`，要在 `uses.states` 里写 `contacts`、`members`。

### 和 AI 说话怎么显示

第 1 版用接通状态（`ai.state`）和字幕（`ai_text`）来显示对话，不据此推断 AI 正在听、想还是说：

| 情形 | 写什么 |
|---|---|
| `connecting` | 正在接通 |
| `active`，`ai_text` 是空的 | 说吧 |
| `active`，有字幕 | 显示字幕。它会留到下一句来才换，不代表还在说 |

- 云端自动断句，不展示手工提交按钮。`connecting` 和 `active` 时都要保留「结束」（`ai_stop`）按钮。
- `ai_text` 只有 AI 说的话，没有用户说的。它和 `ai_emotion` 在对话开始时清空，结束后还留着最后一句，要连同 `ai.state` 一起判断。
- `ai_emotion` 原样来自平台：可能是中文（开心、安慰……），可能是英文，也可能一直是空。只拿来换换表情，不认识的当没有，要紧的事别只靠它说。
- 完整写法见 `examples/hello.lua`。

### 时钟

```lua
uses = { states = { "clock.valid", "clock.hour", "clock.minute" } }
ui.text{ ui.bind({"clock.valid","clock.hour","clock.minute"}, function(ok, h, m) return ok and ui.mmss(h * 60 + m) or "--:--" end), font={num=48} }
```

- `clock.hour` 0~23，`clock.minute` 0~59，`clock.weekday` 1~7（1 是周一），`clock.day` 是从 1970-01-01 数起的天数，只用来比较是不是同一天。都是用户所在时区的本地时间。
- `clock.valid` 是 `false` 时还没校过时，其余四个都是 0，先判断它再显示。
- 只在分钟、日期或 `valid` 变化时通知，最多晚 1 秒。要读秒用 `ui.uptime()`。
- **到点判断不要写 `minute == 0`**：时间会往前或往后跳，那一分钟可能没来过，也可能来两次。写成「今天（`clock.day`）还没做过，而且已经过了那个时间」，把 `clock.day` 用 `ui.save` 存下来。

## 动作

```lua
on_tap = "hangup"                                  -- 直接发动作
on_tap = function(ui, node) ui.post("dial", c) end -- c 是 ui.contacts() 里的一项
ui.post("set_output", { volume=60, muted=false })  -- 省略的保持现状
if ui.can("answer") then ... end                   -- 现在能不能用
```

- 可用动作：`ai_start ai_submit ai_stop dial video_dial answer reject hangup room_join room_talk room_listen room_leave view_open view_close set_output bind_confirm bind_retry bind_cancel wechat_audio_dial wechat_video_dial room_sync device_video_sendonly device_video_sendrecv`。带房间密码的 `room_join_invite` 不给脚本。
- **只能在用户操作（点按、长按、按住、按键）的回调里发**，定时器、`update`、`mount` 里发会报错。这样脚本不能替人接电话或开麦克风。
- 会话代次由运行时自动填，用的是**手指按下时屏幕上那一次**通话或会话。按下后换了一通电话，动作会被拒绝，不会误伤新来的。
- 一直开着说话的做法用 `on_tap` 发 `room_talk`；`on_press` 发的按「按住说话」处理，见「事件」。
- 返回 `true`，或 `false, 原因`（`busy not_found invalid_state not_supported ...`）。`true` 只表示已排队，结果看状态。`room_listen`、`ai_submit`、`ai_stop` 遇到队列忙时由运行时接着试 1 秒，也返回 `true`。

## 事件

`on_tap`、`on_long`（按住 500 ms）、`on_press`、`on_release`（松开或滑出都会来，适合按住说话）。回调参数 `(ui, node)`。
- **一次按下只属于手指真正按下去的那个节点。** 手指从别处滑进来停住，或者按住时换了页、盖住的东西没了才露出来的节点，这一次什么都收不到，抬手再按才算。所以可以放心拿 `on_long` 做「按住才拨、才记、才撤」。
- 手指滑出节点就算离开：先收到 `on_release`，再滑回来不算新的一次，也不再计长按。长按已经触发以后滑走，只多一次 `on_release`。
- 滚动框里：手指一滑动，按着的按钮就收到 `on_release`，不算点按。按在框里的空处 500 ms，长按转给装着这个框的那一层，但那一层没写 `on_press`、`on_release` 时才转。

手指还按着，节点却被删、页面被换、脚本被卸载或被来电盖住时，`on_release` 照样会来一次，实体键的 `release` 也一样。按住期间发过 `room_talk` 或 `ai_start`，而脚本已经不能运行，或者根本没写 `on_release`，运行时会自己发 `room_listen` 或 `ai_stop`，话筒不会一直开着。补来的 `on_release` 里节点可能已经不在，只做收尾，别改它的样子。
可点的节点会自动把可触范围补到小屏 44、大屏 64 像素；滑出范围松手不算点按。

`key(ui, key, event)`：`key` = `main vol_up vol_down ptt call aux1 aux2`（主键、音量加、音量减、说话键、通话键、两个备用键）；`event` = `tap double long press release`。**长按主键永远留给系统**，用来强制回到内置界面，脚本收不到。

每块板有哪些键不一样，先看再写、先看再提示：

```lua
if ui.keys.main then hint = ui.text{ "按主键开始" } end      -- 有这个键才写这句话
if not ui.touch then ... end                                  -- 没有触摸：别画点不了的按钮，改成用键走
if not ui.full then ... end                                   -- 屏只放得下状态或短文字：别摊开整套菜单
```

- `ui.keys.main` 这样逐个问，七个名字都有，不是 `true` 就是 `false`；为 `false` 的键，按了脚本也收不到。写错名字当场报错，不会悄悄当成没有。
- `ui.full` 只在板子说明放不下完整界面时是 `false`。它和有没有触摸是两回事：大彩屏也可能没有触摸。
- 宿主未明确声明键时，所有键都不可用。`ui.touch` 为假时不派发触摸回调。
- **无触摸板默认按键走框**：仅当 `ui.touch == false` 且板卡通过 `keys` 显式声明了至少一个按键时自动启用；有触摸（`ui.touch == true`）或未声明按键时不启用、不画焦点框，触摸行为保持不变。
  - **焦点环与高亮**：运行时按页面节点顺序在可见且未禁用的可交互节点（带 `on_tap`/`on_long`/`on_press`/`on_release` 回调的节点）之间维护默认焦点环，为当前焦点绘制外轮廓高亮框；切页或重建时自动重置焦点到首个可交互节点，当前焦点被隐藏、禁用、删除或切到无交互节点页时自动安全转移或置空；滚动框内的焦点会自动滚入视野。
  - **按键映射（严格仅消费已声明键，绝不抢占长按主键救援）**：`vol_up` 短按移向上一个、`vol_down` 短按移向下一个；声明了 `aux1`/`aux2` 时 `aux1` 与 `aux2` 分别前后移焦（仅声明 `aux1` 时向后单键循环）；仅声明单主键（无 `vol_up`/`vol_down`/`aux1`/`aux2`）时 `main` 双击循环移焦；`main` 短按激活当前焦点（`on_tap`）、按下/松开同步驱动 `on_press`/`on_release`（按住期间节点被隐藏、禁用、删除、换页、暂停或卸载时自动补发松手，未写 `on_release` 时同步自动关闭归属该焦点按住的话筒）；板卡未声明 `main` 时依次回退用已声明的 `call` 或 `ptt` 激活，且回退键 `call`/`ptt` 长按（`long`）在仍停留于原按住焦点时触发该节点的 `on_long`（中途移焦或原节点消失后不误派给新焦点；`main` 长按永远留给系统救援）。
  - **`key()` 优先级**：脚本实现了 `key(ui, key, event)` 时始终先调脚本。返回 `true` 表示本次按键已显式消费，不再触发默认走框；返回 `false` 或不返回（`nil`）时继续交由默认走框处理。
- 主键认双击：按一下要等 0.32 秒、确定不是双击才送 `tap`；双击只送 `double`，前面不会先来一个 `tap`。别的键没有双击。`press` `release` 总是当场就到。
- 旧名 `contact volume_up volume_down` 已改成 `call vol_up vol_down`。写了 `key()` 的脚本里还有旧名，打开时就报错，指出哪一行、改成什么。页名叫 `contact`、变量或字段叫 `contact` 不受影响。


`key()` 里建的定时器、`ui.watch`、时间线，算在当时正显示的那一页头上，换页就清。在 `key()` 里先换页再建，就算新的那一页。没用 `ui.pages`，或者并排放了两组 `ui.pages`（分不清是哪一组），就一直留到脚本卸载，回调里碰节点前先看它还在不在。页里还套着 `ui.pages` 时，只看最外面那一层。

### 远程硬件控制

在脚本返回的表中加上可选的 `hw_control(ui, cmd)`。宿主启用控制通道后，每次回调收到一张新表。无需摄像头、音视频订阅或 AI 对话。产品自行决定如何响应各槽位。

```lua
hw_control = function(ui, cmd)
  if cmd.action == "hold_stop" then
    return {active=false, ok=true, message="已收到停止请求"}
  end
  -- 其他命令沿用默认确认
end,
```

| 字段 | 含义 |
|---|---|
| `control` | 槽位名，取 `dpad_up`、`dpad_right`、`dpad_down`、`dpad_left`、`center` 或 `k1` 至 `k7` |
| `field`、`value` | 配置的字段名和本次动作值，均为字符串 |
| `action` | `click`、`hold_start`、`hold_ping` 或 `hold_stop` |
| `req_id` | 请求标识字符串 |
| `seq`、`ts`、`generation` | 序号、客户端 Unix 毫秒时间、连接代次。以整数传递，超出 Lua 整数上限时用十进制字符串保留原值 |

要自定义回执，返回一张表，必须有布尔值 `active`（是否高亮）和 `ok`（是否成功）。可选的 `message` 是最多 160 个 Unicode 标量的 UTF-8 字符串，空串省略。宿主按原命令关联回执，修改 `cmd` 不会改变关联。返回回执无需手势，`ui.post` 仍需本地手势。

未注册、未返回、返回类型错误、多出字段、提示超长或含非法编码和零字节时，默认回执 `ok=true` 只确认收到。长按开始或续发时默认高亮。脚本出错或超过预算时也会默认确认，并按既有规则停用出错脚本。过期或已断开的连接不再发送。

## 动画

```lua
n:to{ y=0, opa=1, ms=250, ease="out", from={ y=20, opa=0 } }            -- 省略 from 就从现在开始
n:to{ scale=1.06, ms=900, ease="in_out", back=true, loop=true }          -- back 原路返回
n:to{ bg="#f00", ms=200, delay=100, done=function(ui, n) end }
n:stop()  n:stop("rotate")
```

- 可动：`x y w h dx dy opa bg_opa rotate scale scale_x scale_y radius color bg border_width value from to letter_gap`（`from/to` 是圆弧角度，写成 `arc_from arc_to`）。
- `ease`：`linear in out in_out over bounce step`，或贝塞尔 `{x1,y1,x2,y2}`；`x1` `x2` 在 0 到 1 之间，`y1` `y2` 在 -4 到 4 之间。
- 同一时刻有 32 处以上在变，LVGL 会整屏重画；一起动的东西尽量装进一个盒子或骨架组。
- `loop=true, wait=800`：每轮之间停 800 毫秒。
- 节点里直接写 `anim={...}` 或 `anim={ {...}, {...} }`，挂上就开始。
- 时间线：`local t = ui.timeline{ loop=true, {at=0, a, y=0, ms=200}, {at=150, b, opa=1, ms=200} }`，`t:stop()`、`t:play()`。

### 骨架组

头转动时，眼睛、耳朵、刘海要一起走，每层还能自己动：

```lua
local head = ui.rig{ w=150, h=140, pivot={ 0.5, 0.95 },            -- 绕脖子转
  ui.shape{ ... }, ui.image{ "eye", x=42, y=66, pivot={ 0.5, 0.5 } },
  ui.rig{ x=50, y=8, w=50, h=34, pivot={ 0.5, 0 }, anim={ rotate=-9, from={ rotate=9 }, ms=1300, delay=90, back=true, loop=true }, ui.image{ "bangs" } },
}
head:to{ rotate=8, from={ rotate=-8 }, ms=1300, back=true, loop=true, ease="in_out" }
```

- 子节点只能是 `image icon sprite shape clip` 或另一个 `rig`，用 `x y w h pivot rotate scale dx dy` 摆放，不参与弹性布局。
- 不画中间层：运行时把父级变换合到每张图上，一帧只算一次。代价是转动时**每层所在的方框都要重画**，320×240 上 `examples/rig.lua` 的整头转动平均占屏幕 33%，最多 41%；层数和总面积要省着用。
- `ui.rig` 自己只支持等比 `scale`；里面的图可以用 `scale_x`、`scale_y`（眨眼就是 `scale_y=0.1`）。

### 片段

```lua
local pet = ui.clip{ "xiaotai", play="idle", loop=true }            -- 资源包 xiaotai.xav
pet:play("speak", { loop=true })                                    -- 打断当前的；默认等到好接的帧，now=true 立刻切
pet:queue("idle", { loop=true })                                    -- 播完当前再接，最多排 4 个
pet:play("happy", { done=function(ui, n, finished) end })           -- finished=false 是被打断
pet:pause(true)   pet:pause(false)   pet.now                        -- 当前片段名
```

播放器的画布算进 256 KB（208×232 约占 98 KB），一套界面通常只放得下一个。固件没有播放器或片段名不存在时会报错。

## 页面切换

```lua
local pages = ui.pages{ start="home", home=function() return ui.box{...} end, call=function() return ui.box{...} end }
pages:go("call", "up", 250)     -- 转场：none fade left right up down，默认 fade 200
pages.now                       -- 当前页名
```

离开的页会整个删掉，页里建的节点、动画、定时器、绑定、`watch` 一起清掉；再进来重新建。

### 大页面不用自己拆

一次换页、`:add{}` 或 `update` 要建几十个节点时，运行时自己分几拍做，脚本照常从上往下写，不用拆页、不用定时器分批、不用先藏后显。要知道的只有几条：

- 新页没建好之前，屏幕上一直是旧页，不会看到半成品；旧页的动画照走，旧页上的 `on_tap="hangup"` 这类直接写动作名的按钮照样当场生效。
- `pages:go()` 返回时新页已经建好，下一行就能用新页里的节点。
- 这期间来的按键、点按、松手、到点的定时器和新状态都排队，按先后送到，一个不丢；状态只送最新的一份。所以两个回调永远不会穿插着跑。
- 新页里的动画、定时器从页面露面那一刻开始算。
- 20 毫秒只算脚本自己跑的时间，建节点不算；但所有拍加起来最多 1 秒、40000 条指令，死循环照样会被停。页面小、一拍做得完时，和不分拍一模一样。
- 运行时每写完一个节点描述、每建完一个节点就看一次该不该歇，所以几十行 `ui.text{}`、`ui.box{}` 连着写没有关系，写在页面函数里也一样。**纯计算歇不了**：循环里算坐标、排序、洗牌，中间一个节点都不写，就全算进那 20 毫秒。按目前量到最慢的板折算，连着算 8000 条指令左右就到头（待实板验证）。算得多就边建边算，每写一个节点算它自己那一份；不建节点的用 `ui.after` 分几次。
- `mount` 和 `start` 那一页不分拍，它们有自己的上限（见「边界」），所以起始页也别堆太多。
- 建节点能分拍，**排版不能**：新页露面前 LVGL 要一次排完整页，那一下画面会停住。长短主要看这一页有几个节点，估算每 10 个约 4 毫秒，80 个约 30 毫秒，待实板验证。要切页顺，按这个次序省：
  1. 少放节点。几块不单独变的装饰合成一个 `ui.shape` 或 `ui.sprite`；只为留空而套的盒子换成 `pad`、`gap`；看不见的弹层等要用再建。
  2. 大小已经知道的写死 `w` `h`，位置固定的直接写 `x` `y`。同一张 81 个节点的页，估算全自动排版 70 毫秒、`flex` 加写死宽高 43 毫秒、直接写 `x` `y` 34 毫秒。
  3. 只给一两个小件写死宽高，量不出差别，不用费这个事。

## 其他

- 定时器：`ui.after(ms, fn)`、`ui.every(ms, fn)`（最短 50 ms，最多 16 个），返回值 `:stop()`。
- `ui.every` 按原定节拍走：第 k 次在开始加 k 倍间隔，误差不累积。某次来晚了，下一次仍在原来的格子上；晚了不止一拍，中间的就没了，不补发。所以要算「过了多久」，用 `ui.now()` 或 `ui.uptime()` 相减，别数它来了几次。被来电等内置页盖住再回来，从头数一个整间隔。
- 存数字：`ui.save("coins", 12)`、`ui.load("coins", 0)`。最多 16 个，32 位整数，名字不超过 15 个字母。运行时合并写入，别当计时器用。
- 尺寸：`ui.w ui.h`、`ui.large`（大屏）、`ui.touch`、`ui.keys`、`ui.full`（见「事件」）、`ui.dp(n)`（小屏原样，大屏放大）、`ui.font_px`。
- `ui.now()` 毫秒（动画时钟）、`ui.uptime()` 开机秒数（算「过了多久」用它；几点几分看「时钟」）、`ui.random(a,b)`（种子由宿主在打开脚本时给，板上用硬件随机数；电脑预览不给种子，每次是同一串，截图才能复现）、`ui.mmss(秒)`、`ui.mix("#a","#b",0.5)`、`print(...)` 打到日志。
- 语言自带：`ipairs pairs next select type tostring tonumber assert error`；`math`：`floor ceil abs min max sin cos atan sqrt pi random huge tointeger`；`string`：`sub len rep byte char format upper lower`；`utf8`：`len sub char`（按字，不是按字节）；`table`：`insert remove concat unpack sort`。
- 用了 `ui`、`string`、`table`、`math`、`utf8` 里没有的名字，会报「没有 ui.button 这个名字」。只是问一问不算错：`if ui.chime then ... end` 里没有就是 `nil`，日志里会说一句。`ui.w` `ui.h` `ui.keys` `ui.state` 这些要到 `mount` 里才有。
- 变量都要先写 `local`。读一个没声明过的名字，或给它赋值，会当场报错并指出行号，多半是拼错了，或者 `local` 写在了用它的地方后面。
- **没有**：`io os package require load dofile debug coroutine pcall setmetatable`，字符串没有模式匹配。

## 提示音

```lua
local ok, why = ui.chime("done")     -- "tap" 轻点一下，"done" 做完了，"alert" 该注意了
if not ok then hint:show() end       -- 没响时要在画面上看得出来
```

- 不用写进 `uses`。返回 `true`，或 `false, 原因`：`muted`（扬声器静音或音量为 0）、`busy`（来电、通话、对讲、和小钛说话、远程查看，或喇叭被占用）、`too_often`、`not_supported`（没有喇叭）。
- 限频：`tap` 后 0.15 秒、`done` 后 0.8 秒、`alert` 后 1.5 秒内不再响；10 秒内最多 10 声。
- 不能在 `mount` 里响，会报错。定时器、点按、按键、`update`、`watch` 里都可以。
- 来电、静音、脚本被盖住、切走或出错时，声音立刻停，定时器也停；没提醒成的事，回来后要自己补。

## 边界

| 项 | 上限 | 超了会怎样 |
|---|---|---|
| 内存（虚拟机堆 + 图形 + 节点） | 256 KB | 回到内置界面 |
| 一次回调 | 脚本自己跑 20 ms，或 40000 条虚拟机指令；建节点另算，全部加起来 1 秒 | 回到内置界面 |
| 加载；搭首页（`mount` 和 `start` 那一页） | 各 400000 条指令、1.5 秒，建节点算在内 | 不切过去 |
| 节点 | 400 个；套 20 层；列表套列表 8 层 | 回到内置界面 |
| 函数套函数 | 一个函数还没返回，又当场跑进另一个：`table.sort` 的比较函数、`ui.bind` 的函数、`go` 和 `add` 当场搭的页面函数、`play` 当场打断旧片段时的 `done`。合计 8 层 | 回到内置界面 |
| 源码嵌套 | 括号和表约 30 层，函数约 10 层 | 打不开，说明套得太深 |
| 数值 | `w h` 0~4000，`x y dx dy` ±8000，百分比最大 200%，`pad` 0~1000，`border` 0~200，`shadow.size` 0~100，`scale` 0~16，其余见报错 | 报错带行号，并写出允许的范围 |
| 整块转动、缩放（图片除外）、`clip` 圆角裁剪 | 要一块和节点一样大的画面内存（宽×高×4 字节，按变换前算），缩得再小也一样 | 放不下就先不画这个节点，日志带行号 |
| 一段文字 | 4096 字节 | 报错 |
| 一个矢量图形 | 1200 段（曲线会拆成多段） | 报错 |
| 脚本源码 | 64 KB，只收文本，不收字节码 | 不加载 |
| 定时器 | 16 个，最短 50 ms | 报错 |

脚本出错时预览会打印行号并退出；设备上 1 秒内回到内置界面，通话不受影响。

## 来电、联网、绑定没画怎么办

脚本可以完全不管这些，运行时会替你兜住：没声明自己会画的，就暂停脚本、把内置 C 界面盖在前面，过去以后回到原来那一页，脚本里的变量和计时都还在。

| 状态 | 声明了这些就归你画 | 没声明 |
|---|---|---|
| 来电响铃 | 动作 `answer`，加上 `reject` 或 `hangup` | 内置来电页接管，一直到这通电话结束 |
| 呼出、通话中 | 动作 `hangup` | 内置通话页接管 |
| 联网设置（`provisioning` 不是 `off`） | 状态 `setup_name` | 内置设置页接管 |
| 绑定（等待、确认、保存、失败） | 状态 `binding.code` | 内置绑定页接管 |

声明了就要真的画出来，运行时只看清单，不检查页面上有没有按钮。通话结束后内置页会多留 2 秒显示原因。接管那一刻手指如果正按着屏幕，这一下不算数，不会误接或误挂。

## 示例

`examples/hello.lua`（范本，15 个场景都处理了）、`examples/tour.lua`（能力一览）、`examples/rig.lua`（骨架组）、`examples/water.lua`（喝水打卡：存档、跨日清零、倒计时、按键）。

## C 侧怎么接

```c
#include "xiaotai/ui_switch.h"
ui_switch_t *sw = ui_switch_create(root, w, h, &builtin_face);     /* builtin_face 是内置 C 界面，也是退路 */
ui_switch_to_lua(sw, &host, source, length, "home.lua");           /* 先装好新的，成功才拆旧的；失败留在原界面 */
ui_switch_tick(sw);                                                 /* 每次 LVGL 循环调一次：喂快照、发现出错就退回 */
ui_switch_rescue(sw);                                               /* 长按主键，任何任务都能调，不加锁 */
```

内置 C 界面要会画来电、通话、联网和绑定：它既是出错时的退路，也是脚本没画这些时的接管页（见上文）。

切换只换页面，不碰通话和会话。`ui_switch_report()` 给出上次退回的原因、次数和耗时。宿主函数表 `lua_ui_host_t` 提供字体、图片、存数字、日志、内存分配、计时和片段播放器，见 `include/xiaotai/lua_ui.h`。

### 接入远程控制

宿主按需编入 `assembly/lua_hw_control.c`。每个会话用一份全零初始化的 `lua_hw_control_t`，桥接队列有四个位置。各步骤由各自的单一调用者执行。

1. 会话所有者用 `xiaotai_cloud_service_set_hw_ctrl_handler(session, lua_hw_control_offer, &bridge)` 注册。没有订阅者或队列已满时直接交给云服务默认确认。

2. 在 LVGL 任务挂载脚本后调用 `lua_hw_control_bind(&bridge, lua_ui_has_hw_control(ui) ? lua_ui_hw_control : NULL, ui)`。每轮调用 `lua_hw_control_tick(&bridge, generation)`，传入当前已连接的代次，断开时传零。一次最多处理一条，暂停或忙时默认确认。

3. 在工作线程调用 `lua_hw_control_take(&bridge, &ack)`。仅成功时调用一次 `xiaotai_cloud_service_send_hw_ctrl_ack(session, &ack)`。云服务发送前复核代次，超时后不要重发。

4. 主动卸载、切换或销毁切换器前，在 LVGL 任务调用 `lua_hw_control_bind(&bridge, NULL, NULL)`，继续处理已排队的命令。关停时先注销会话处理器，再排空队列、停止两端调用，最后释放会话与桥接对象。

搭配 `ui_switch_t` 时，每轮先调用 `ui_switch_tick(sw)`，再读取 `ui_switch_lua(sw)`，最后才调用 `lua_hw_control_tick()`。脚本故障或 `ui_switch_rescue(sw)` 触发回退时，切换器可能已经释放旧脚本。若当前脚本已变更或变为空，立即调用 `lua_hw_control_bind(&bridge, NULL, NULL)` 解绑，不能再访问旧脚本。若有新脚本，按第 2 步绑定。

接管页只会暂停脚本，`lua_ui_has_hw_control(ui)` 仍能查到订阅。暂停期间命令默认确认，恢复后沿用原绑定。脚本未变更时无需重复绑定，否则已排队的命令会按旧绑定处理。
