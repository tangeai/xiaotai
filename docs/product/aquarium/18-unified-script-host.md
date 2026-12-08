# 鱼缸脚本应用开发

Lua 5.4.9 是推荐开发语言，也是固件内置的鱼缸 Demo。MicroPython 1.29.0
Embed 使用同一固件、API 1、安装格式、权限和回退机制。当前本地候选为 CoreS3-Lite ILI9342C `2.1.2+build.242`，只开放鱼缸入口，一次运行一个包。
两套应用各自实现鱼、水草、游动、投喂、成长以及跨设备的房主场景同步。
[Lua 鱼缸源码](../../../product/lua_apps/aquarium.lua) · [MicroPython 鱼缸源码](../../../product/python_apps/aquarium.py)

## 写程序和换包

Lua 返回一帧函数，Python 定义 `step()`。例如，下列两个程序在画布中心绘制方块。

```lua
return function()
  local _, w, h = host.env()
  host.rect(w//2-12,h//2-12,24,24,0x67d499)
end
```

```python
def step():
    _,w,h,_,_,_,_,_=host.env()
    host.rect(w//2-12,h//2-12,24,24,0x67d499)
```

应用包 `XSA1` 声明解释器、API、入口、6 字节应用 ID、修订版和权限。SHA-256 校验传输完整性。
`aquarm` 的两套源码共享四字存档结构。独立实验应用应选择不同 ID，比如 `blocks`。

```sh
mkdir -p .local/script-apps
for language in lua python; do
    if [ "$language" = lua ]; then extension=lua; else extension=py; fi
    python3 tools/script_package.py pack "$language" aquarm 1 \
      "product/${language}_apps/aquarium.${extension}" ".local/script-apps/${language}.xsa" \
      --permission rtc --permission audio --permission ai --permission events --permission keys
done
python3 tools/tests/test_dual_script_host.py
```

离开鱼缸页，在已授权和独占的 USB 控制台安装。使用本次打包的摘要、精确的固件版本和一个新的采集目录。

```sh
python3 tools/script_package.py verify "$package" "$sha"
python3 tools/script_package.py install-usb "$package" "$sha" \
  --port "$port" --firmware "$firmware" --capture-dir "$private_trace"
```

进入鱼缸后用 `script-app status` 查看引擎、运行帧、峰值内存、墙钟和存档。
`script-app native` 切回原生，`script-app companion` 启用脚本。
退出鱼缸后，`script-app rollback companion` 校验并恢复上个有效包，首个替换包可退回内置 Lua。
安装会在写槽前验证摘要、加载和试跑首帧。运行故障退回原生，并异步记录包代次。下次启动优先选择其余已验证的缓存，或使用内置包。

## API 1

| 函数 | 两种语言共用的约定 |
| --- | --- |
| `host.env()` | API、逻辑画布宽高、完整显示宽高、旋转、布局代次和能力位。逻辑原点为应用安全绘图区左上角，宿主系统栏在画布外。 |
| `host.input()` | 相对启动毫秒、有效点击坐标、会话在线状态、最近对端整数、会话代次、访客角色和发送时隙。未点击为 −1，缺消息为 nil / None。 |
| `host.event()` | 依次为触摸阶段、指针、触点 X/Y、按键、生命周期、类型化平台事件掩码和阶段值。触摸阶段 0–4 对应无、按下、移动、抬起、取消。同一触点、未拖动且松开仍在画布才产生点击。控件命中可用 `host.hit(x,y,left,top,w,h)`。 |
| `host.rect(x,y,w,h,rgb[,round])` | 提交实心矩形。覆盖整幅画布相当于清屏。坐标与触点使用同一逻辑空间。 |
| `host.text(x,y,rgb,text)` | 提交至多 32 字节的文字，限固件产品字库支持的字形。 |
| `host.sprite(x,y,w,h,scale,rgb,mask)` | 二值掩码式单色应用素材。每行 `#` 填色、`.` 透明，宽高各至多 16，倍率 1–4。 |
| `host.store(index[,value])` | 读取或写入 1–4 号有符号 32 位存档字。按应用 ID 隔离，成功帧低频写入，正常离页补提交。 |
| `host.rtc.state()` | 阶段、审批句柄、会话代次、麦克风状态、本次可信操作、同意句柄、上一帧票据、上一帧入队状态。 |
| `host.rtc.contacts([index])` | 读取已授权的设备联系人展示名或数量，索引从 1 起。 |
| `host.request(action,handle)` | 提交可信拨号、审批、拒绝、取消、离访、麦克风、视频、提示音或 AI 对讲请求。收到同一操作的可信点击且同意句柄匹配才可提交。正数为票据。 |
| `host.rtc.respond(handle,accept)`、`host.rtc.leave(handle)`、`host.audio.set_mic(handle,on)` | 对应通用请求的便捷入口。固件的快捷关麦仍可独立执行。 |
| `host.send(value)` | 向已授权的当前会话发送一个有符号 32 位业务值。保留 −1。最多每秒五次，重复与重发由应用协议处理。 |
| `host.audio.activity()`、`host.ai.state()` | 查询本地与对端声音活动、AI 空闲/连接中/已连接状态。设备或权限不支持时返回 nil / None。 |

能力位与权限值为 RTC=1、音频=2、视频=4、AI=8、事件=16、按键=32。
设备适配器提供有效能力，权限还需包声明和用户许可。返回码依次为 0 成功、−1 未授权、
−2 已过期、−3 忙、−4 不支持、−5 无效和 −6 图元超限并中止本帧。
CoreS3-Lite 的双解释器候选没有视频适配器；视频测试使用明确标注的带能力夹具。

平台事件位为联系人=1、来访审批=2、会话阶段=4、AI 状态=8、布局=16。经过本地身份和代次校验
的 MQTT 来访及联系人结果通过这些类型化快照可见。连接结果看状态与相应代次，入队回执仅说明请求已送进固件。
主按键事件值 1 和 2 对应单击及双击观察，保留固件原有操作。生命周期值 0–3 为开始、继续、暂停、退出。
暂停和退出帧不提交绘图、存档或外部动作。

两种 VM 都限制在 64 KiB 的逻辑分配预算，稳态帧使用 3 ms 在核配额和 3 ms 发布目标，并受有限 VM 指令约束。墙钟可能包含任务抢占；短暂迟到且无外部事务时可有界沿用已发布帧。单帧至多 64 个图元、8 条文字和两屏矩形像素。包载荷至多 4 KiB，
压缩后可携带 8 KiB 源。脚本接触的是宿主提供的对象和业务值。凭据、驱动、原始 MQTT、
TiRTC SDK 句柄和音视频缓冲留在固件。应用不直接读写原生 AQP1 存档。

## 加载耗时与故障隔离

鱼缸在低优先级加载任务中准备新 VM，等待首帧期间继续原生绘制。Lua 的受限分配和
MicroPython 的固定区使用 PSRAM。内部堆不足、加载失败或切页均保留原生路径。
解包、VM 建立、编译和顶层执行分别受 8、20、40 和 12 ms 执行配额。没有有效在核样本时按墙钟执行。脚本可在受限顶层预备静态图元，首帧准备只在有效在核样本存在时使用 4.5 ms 一次性执行配额。输入导致的加载重试与缺少采样的情况保留 3 ms；布局或会话换代的稳态重建使用原帧配额。
编译结束后校验其耗时，顶层另有 VM 钩子。UI 可在 300 ms 后放弃仍未完成的加载，
迟到结果由加载任务释放。每帧的已有预算继续生效。

内置 Lua 由构建所用的同版 Lua 编译为 ESP32-S3 对应格式，固件只为 ROM 记录启用这个路径。
USB 仍只接收 Lua 或 MicroPython 源码，普通 Lua 包在安装时试编译，挂载时重新建立 VM。
取消时 Lua 源码读取会中止，MicroPython 仍在相应的阶段边界检查取消和时间。

串口的 `script-load` 行给出各阶段、排队等待、VM 峰值和前后内部堆。
`script-load-profile` 补充任务调度在核时间、始末核、频率、优先级及是否使用内置产物。
在核时间仍包含同核中断等开销，和墙钟相减可估算调度等待。
`ui-handoff-us` 表示加载完成到 UI 处理结果的间隔。内部堆启动低水位为累计值，
要结合加载前后低水位、空闲量和最大连续块解读。墙钟包含调度时间。

新的持久隔离记录必须同时匹配固件版本、包 SHA-256 和缓存代次。旧版的代次隔离键
保留供旧固件回退。临时内存不足和墙钟失败期间退回原生，该次启动内隔离故障包，
重启后允许重新尝试。

## 实板验收顺序

1. 首次仅测 21201。核对设备身份、屏幕变体、当前镜像与独立回退材料，保留旧隔离键。首次进入鱼缸先收集完整加载阶段、堆与首帧证据。在同板先取原生基准，再用同一应用镜像依次安装 Lua 与 Python，检查版本、包摘要、首帧和实屏。分别记录真实触摸、滑出取消、按键、投喂吞食和成长。
2. 验证断网启动、软件重启、实际切断 USB 与独立供电后的恢复。等待一次存档回执再切电，确认应用存档和原生 AQP1、绑定及配网均按预期。测错误 SHA、错误 ABI、首帧异常、运行后故障、包回退与原生切换。
3. 首板通过并由 Home 协调后再刷第二台。双板同版本，用房主和访客各一次，交叉运行 Lua/Python，验证来访审批、拒绝、取消、退访和重新连接。测混合原生语音兼容、快捷关麦、AI 与到访的互斥、提示音不干扰通话。实物听感与设备过滤后的测试音证据各自留档。
4. 用相同场景、固定投喂时刻与每种模式各 60 秒稳定窗，分开记录空闲窗和双向 TiRTC 窗。收集帧间隔分位数、送屏耗时、解释器步进、丢帧、内部 DMA 堆与最大块，以及 AEC/播放欠载、时延和接通前后水位。CPU 时间在无统计接口时记不可用。
