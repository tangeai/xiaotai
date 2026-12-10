# 小钛 Lua 应用开发

本页保留 build.226/228 的 Lua 单引擎接入。当前 Lua 首推的双解释器开发与换包步骤见
[统一脚本框架开发指南](18-unified-script-host.md)。

CoreS3-Lite ILI9342C 的本地候选提供 Lua 5.4 源码装载。用同一固件测试两个应用。方块在独立页点按移动。鱼缸可独立离线运行，也可接入原生鱼缸入口已有的审批、关麦、到访与音频会话。当前实板验收待进行。 [候选状态](12-current-status-and-rtc-apps.md)

## 编写、打包和调试

每个应用是 UTF-8 Lua 源文件。文件执行一次并返回逐帧函数。接入接口版本见 `host.version`。`--rtc` 在包头声明接入授权会话服务。设备只在已安装的鱼缸伴随页授予该权限。六位小写字母或数字的应用 ID 用于匹配进度与对端消息。同一个 ID 的升级应兼容其存档。每个入口只留最近写入的一个应用档案，换到另一个 ID 写存档会替换该记录。

```lua
local x = 24
return function()
  local elapsed, touch_x = host.input()
  if touch_x >= 0 then x = touch_x < 288 and touch_x or 288 end
  host.rect(0, 0, 304, 192, 0x14223c)
  host.rect(x, 24, 16, 16, elapsed % 1000 < 500 and 0xfcad61 or 0x6bcaff, true)
end
```

```sh
mkdir -p .local/lua
blocks_digest=$(python3 tools/lua_app.py pack blocks product/lua_apps/blocks.lua .local/lua/blocks.luaapp)
fish_digest=$(python3 tools/lua_app.py pack aquarm product/lua_apps/aquarium.lua .local/lua/aquarium.luaapp --rtc)
python3 tools/lua_app.py verify .local/lua/aquarium.luaapp "$fish_digest"
python3 tools/tests/test_lua_app.py
```

本地测试直接调用固件使用的 Lua 核心，执行正常与异常输入。参考 [方块源码](../../../product/lua_apps/blocks.lua) 和 [鱼缸源码](../../../product/lua_apps/aquarium.lua)。应用修改后重新打包并核对 SHA-256。

## 版本 1 接口

| 函数 | 约定 |
| --- | --- |
| `host.input()` | 返回本次运行经过的毫秒数、点按画布坐标、已授权会话布尔值、最新对端整数、会话代次、访客角色和发送时隙。无点按为 −1，无对端值为 nil。 |
| `host.rect(x,y,w,h,color[,round])` | 画 304×192 画布内的实心矩形或圆角矩形。颜色为 RGB 整数，右下超界裁剪。 |
| `host.rect_batch(x,y,w,h,color,round,...)` | 按序提交 1–6 个矩形，每组六个字段。整批遵循单矩形的裁剪与全帧绘制配额。 |
| `host.rect_template(x,y,w,h,color,round,...)` | 在脚本中组装最多六个相对坐标矩形，获得可重复使用的不透明模板。 |
| `host.rect_layer(template,x,y,dx,dy,mask)` | 在原点 `(x,y)` 重放模板；掩码从最低位对应第一个矩形，选中的矩形另偏移 `(dx,dy)`。同样检查裁剪与全帧配额，失败时整批不提交。 |
| `host.sprite(x,y,w,h,scale,color,mask)` | 画 Lua 源内的单色像素素材。掩码按行展开， `#` 为填色， `.` 为透明。宽高各至多 16，倍率 1–4，连续填色像素合并为图元。 |
| `host.store(index[,value])` | 读写 1–4 之间的四个有符号 32 位存档。仅成功帧提交，保存约每 5 秒一次，离页时补提交。 |
| `host.send(value)` | 在已授权会话内提交一个有符号 32 位整数。每帧与每次会话仅保留最新值，最多每秒发送五次。保留 −1 为无值。 |

没有通用标准库、文件、网络、模块加载和调试接口。一个 VM 最多分配 64 KiB 的分配请求，帧最多约 4,096 条 Lua VM 指令、3 ms 墙钟、64 个图元和两屏像素。包载荷至多 4 KiB。可用有界压缩携带展开后至多 8 KiB 的 Lua 文本，展开临时堆纳入 64 KiB 上限。载入与顶层执行设 40 ms 检查和指令上限。解释与渲染分别测量。墙钟包括任务被抢占的时间。

鱼、水草、游姿、素材、投喂位置、吞食与成长由 `aquarium.lua` 实现。主机在接入已有鱼缸页面时提供审批外框和授权会话，底层认证、麦克风、TiRTC、原生档案由固件管理。Lua 写自己的存档，不能写 AQP1。对端消息用于交换鱼的位置、朝向、成长、投喂与房主场景。

## 在测试固件上换包

先核对实际完整固件版本和 ILI9342C 变体，再在独占 USB 串口上运行安装器。在菜单中操作，先离开当前脚本页。下面以已核验候选的变量为例。

```sh
python3 tools/lua_app.py install-usb .local/lua/blocks.luaapp "$blocks_digest" \
  --route local --port "$port" --firmware "$firmware"
python3 tools/lua_app.py install-usb .local/lua/aquarium.luaapp "$fish_digest" \
  --route companion --port "$port" --firmware "$firmware"
```

用 `script-app open` 检查本地页，用 `script-app open-companion` 离线检查鱼缸包。用 `script-app companion` 启用鱼缸入口内的 Lua 渲染，再进入鱼缸。用 `script-app status` 查 ID、缓存槽、帧数、VM 峰值、墙钟和存档。

用 `script-app native` 切回原生画面。在脚本页关闭后可用 `script-app rollback local` 或 `script-app rollback companion` 校验并恢复另一槽的旧包。安装先验证 SHA-256 和 Lua 首帧，通过才写缓存。启动读取最新有效槽。脚本运行异常停用当前代，独立页返回菜单，鱼缸入口退回原生绘制。

Lua 鱼缸提供三组投喂、按有效运行时间变色和长草、访客入场及退出恢复。已实现的场景使用自己的存档、房主水景协议和简笔素材，原生鱼缸的可信墙钟、完整动画与 AQP1 场景未等价移植。

远端鱼同步、审批、关麦、LCD、存档断电与语音实时性仍待实板核验。设备端 HTTPS 取包待设计。

## 受控会话和音频

| API | 约定 |
| --- | --- |
| `host.rtc.state()` | 返回阶段、邀请 ID、活动会话 ID、麦克风状态、可信按钮动作、同意凭据、上一帧的回执序号和入队错误码。请求入队后，用下一次邀请或会话状态判断结果。 |
| `host.rtc.contacts([index])` | 读取授权的本地设备联系人数量，或按 1 起始索引读取展示名。只读快照，不触发网络，也不向 Lua 暴露设备标识或凭据。 |
| `host.rtc.respond(invite,decision)` | 仅在房主按下固件的同意或拒绝按钮后有效。动作、凭据、邀请 ID 必须一致。 |
| `host.rtc.leave(session)` 与 `host.audio.set_mic(session,on)` | 只接受当前会话对应的可信返回或麦克风按钮动作。返回正数为请求票据，负数表示拒绝。再次显示完整通话状态由固件确认。 |

Lua 每帧最多提交一个成功的受控请求。过期凭据、缺少权限和会话错配均拒绝。默认折叠关麦仍由设备快捷控件处理。联系人选择和邀请首发沿用固件入口，Lua 首发 API、提示音及音频活动订阅待接续。

```lua
local rtc=host.rtc
return function()
  local _,invite,session,_,intent,handle=rtc.state()
  if intent==rtc.ACCEPT and handle==invite then
    rtc.respond(invite,true)
  elseif intent==rtc.MUTE and handle==session then
    host.audio.set_mic(session,false)
  end
end
```

Lua 鱼缸由房主选择水景版本。访客收到并确认后进入房主水景，换代和离访清除远端状态，恢复本地游姿和水景。短暂丢包保留已接收的房主快照；未匹配 Lua 协议的旧端仍走现有到访和原生语音。位置可覆盖，投喂由应用序号去重，传输仍为有界、尽力而为。

用 `python3 tools/tests/test_aquarium_mic_lvgl.py --capture .local/lua/visual` 复现 LVGL RGB565 送屏前截帧。宿主模拟授权消息与接收次序。实际 LCD、实体按钮、电容触摸、I²S 和双板 TiRTC 仍待测。
