# CoreS3-Lite 脚本应用候选与验收

## 选型

首轮使用 XAP1 声明式场景程序。源文件描述配色、图形、输入条件和整数状态更新，编译成定长记录，只允许向前分支。每帧最多 192 条指令、32 个图元，裁剪后的总图元面积最多为两块应用画布。应用运行时不动态分配内存。指令循环每八条检查一次 1.5 ms 单调时钟预算，提交状态前再检查一次。超限丢弃当帧状态、绘图和消息，停止该应用。此预算覆盖解释器，LVGL 绘制及送屏另测。

受限 Lua 5.4 可以用独立 allocator 限制状态分配，用 count hook 中止 Lua 指令。宿主仍需管理 GC、递归、库白名单以及每个 C API 的执行时间。CoreS3-Lite 上现阶段只需少量整数与图元，而且语音和屏幕共享 MCU，因此先验证固定内存和固定执行上限的方案。代价是程序表达力有限，新增动作需要更新 XAP 版本或指令契约。Lua 和脚本的实板资源差值未测。 [Lua 5.4 参考手册](https://www.lua.org/manual/5.4/manual.html)

## 包、宿主与迁移

- `XAP1` 包使用 4 字节魔数、6 字节小写应用 ID、16 位小端指令数和每条 8 字节的小端指令。包上限 1,548 字节。设备验证结构和由本地安装者提供的 SHA-256。升级信任来自独立核对的摘要。持久状态是每种入口最后使用的应用 ID 和四个有符号 32 位整数。
- 宿主向应用提供 304×192 图元画布、33 ms 更新、点击坐标、四个持久寄存器和可选对端数据。没有脚本访问文件、任意网络、系统 API、麦克风、设备身份或 AQV1 数据的入口。持久状态通过后台任务写入 NVS，游玩期间最多每 5 秒提交一次，离页提交未写入的改动。
- `blocks.json` 在独立页中移动方块。`aquarium.json` 定义水色、水草、石头、鱼形、游动、投喂与成长。食物约 24 次更新后计入成长，最多 60 次。脚本存档与 AQP1 分离。现有原生鱼缸代码用于对照、兼容和回退。
- 鱼缸迁移层复用原来的一对一到访审批、AQV1、通话、开麦和退出。现有协议进入已授权代次后，迁移适配器每秒最多提交五个最新位置消息，消息 14 字节。缓冲高于 8 KiB 时跳过发送，旧代次、错误应用 ID、超一秒的消息不参与画面。收到匹配应用发出的有效位置才画访客鱼。普通通话和服务端接口沿用既有路径。
- USB 安装器每条 append 最多发送 20 字节，控制台暂存，校验后写到同入口的另一个 NVS 槽。重启选择通过校验的最新槽，损坏回到上一份。运行超限时本次开机禁用该代，鱼缸回到原生画面，独立页回到菜单。应用包与传输独立，以后可在远程管理端选择设备与应用，再由设备 HTTPS 拉取同一格式。

源码入口见 [纯 C 宿主](../../../product/include/xiaotai_script_app.h)、[示例程序](../../../product/script_apps/) 和 [USB 工具](../../../tools/script_app.py)。

## 本机安装与恢复

以下步骤用于首板启动冒烟后的验收。事项 e389 已在 21201 验证 USB 安装、离线运行、缓存重启恢复和坏包拒绝。已取得原生空闲性能基线。脚本在性能窗开始前触发步进配额停止，首板已恢复 build.164。

本机复测记录在 `.local/diagnostics/script-app-cache/report.md`。

```bash
firmware=2.1.2+build.173
candidate="output/validation/$firmware-candidate/m5stack-cores3-lite"
appdir="$candidate/apps"
port=/dev/cu.usbmodem实际设备

(cd "$candidate" && shasum -a 256 -c SHA256SUMS)
(cd "$appdir" && shasum -a 256 -c SHA256SUMS)
python3 tools/script_app.py install-usb "$appdir/blocks.xap" \
  "$(shasum -a 256 "$appdir/blocks.xap" | cut -d ' ' -f1)" \
  --route local --port "$port" --firmware "$firmware"
python3 tools/script_app.py install-usb "$appdir/aquarium.xap" \
  "$(shasum -a 256 "$appdir/aquarium.xap" | cut -d ' ' -f1)" \
  --route companion --port "$port" --firmware "$firmware"
```

同一端口只交给一个串口程序。Python 环境需要 pyserial，可使用装有 ESP-IDF 工具的环境。安装工具先同步当前命令会话，再核对本次查询返回的完整版本行。若串口打开时收到 ESP32-S3 的 USB 重启记录，允许重新同步一次。

传包逐条验证完整命令回显和成功回执，遇到短写、行内提示符、拒绝或超时立即停止。若 `install` 请求发出后未收到确认，先打开相应入口，从启动日志和 `script-app status` 核查缓存槽与应用是否已经切换。确认未提交且设备版本相符后，可重新从 `begin` 开始，清掉本机未提交的暂存。也可用 `tools/script_app.py console` 生成等价命令并逐行发送。

复测可传入 `--capture-dir`，每次指定现有私有父目录下一个新的路径。工具创建权限为 `0700` 的目录和权限为 `0600` 的 `rx.bin`、`tx.bin`，保留收发原始字节。按设备与尝试分开存放在 `.local/diagnostics/`。

通过 `script-app open` 打开独立应用，点两个相隔位置确认方块跟随，再从左上返回。用 `aquarium-open` 或已有鱼缸入口打开脚本鱼缸，`script-app status` 应显示 `id=aquarm`。`script-app native` 切回原生对照，`script-app companion` 恢复脚本。升级某个入口的包之前先离开该入口。

重启恢复测两轮。点水后观察饲料和成长，等串口出现 `saved aquarm value=1` 等检查点。关闭 Wi-Fi AP 后断电重启，用 `script-app open` 和 `script-app open-companion` 从本地控制台重开两个应用，核对屏幕与 `state0`。退出应用页后安装下方的坏包。包能通过文件摘要校验，首条指令非法，因此设备应拒绝。重启后仍应能打开原包且保留成长。最新槽校验失败、旧槽可用和两个槽均不可用由宿主 NVS 替身覆盖。

```bash
bad=.local/diagnostics/script-app/bad.xap
mkdir -p "$(dirname "$bad")"
python3 -c 'import sys; from pathlib import Path; p = bytearray(Path(sys.argv[1]).read_bytes()); p[12] = 255; Path(sys.argv[2]).write_bytes(p)' "$appdir/aquarium.xap" "$bad"
python3 tools/script_app.py install-usb "$bad" \
  "$(shasum -a 256 "$bad" | cut -d ' ' -f1)" \
  --route companion --port "$port" --firmware "$firmware"
```

## 两板验收与性能对照

1. 在同一候选分别选 `native` 与 `companion`。固定两板摆位、亮度、Wi-Fi、固件和包摘要。先测 60 秒空闲和 60 秒按相同节律点水，再做到访并双向开麦。每个条件重复三次、交替顺序并交换发起端。
2. A 在鱼缸从设备通讯录向 B 发起。B 仍在鱼缸，先确认拒绝和退出不会出现第二条鱼。再发起并实体点同意，确认两边都有第二条鱼及对方的位置更新。开麦后可分别循环播放仓库内的 `ai_ack_female_8k.wav` 与 `ai_ack_male_8k.wav`，固定循环间隔、扬声器距离和音量，保留两边录音。中途两边各点水一次。退出后确认语音结束、访客鱼消失、本机成长保留。以一边原生一边脚本补测混合模式。 [测试音源](../../../product/assets/audio/prompts/)
3. 每段开始分别执行 `script-app metrics-reset`，段末记录 `script-app status`、`aquarium-status` 和双侧录音或录像。记录观测时长、各板已播放帧和接收丢帧。其中面板刷新完成间隔采用 5 ms 桶的 P50/P95 与最长间隔，包含 SPI 送屏和抢占。窄范围视觉损坏重画会反映在像素计数中。
4. 记录累计和峰值送屏墙钟耗时 `render-wall-ms`／`render-wall-max-ms`、解释器墙钟峰值和内部空闲／最大连续块。build.173 移除脚本 tick 挂钩。允许 FreeRTOS 任务统计的配置可由控制台任务读取 CPU 时间，当前 TiRTC ABI 下该指标显示 `lvgl-cpu-us=na`。当前最小内部堆是自开机以来的低水位，需对等的冷启动顺序。音频记录 `call-dma-gap-count` 与 `call-dma-gap-us`、写失败、播放计数与听感。该 gap 只累计成功写之间超过整环容量的保守下界，无法计入阻塞写内部的空档、首帧或尾帧，录音仍必需。
5. 报告两模式的同条件差值、原始串口时间、对照工况及异常次数。脚本模式仍运行原生 AQV1 会话维护，数据反映当前迁移实现。通过条件包括脚本预算无触发、离线重开和坏包后保持原包、两板语音和触控可用。将帧间隔、播放短缺和资源余量的实测值写入报告，再决定是否发下一版。build.164 的历史宿主送屏像素可作上下文，不用于推算本候选帧间隔或 CPU 时间。

## 当前证据

- 宿主运行两个实际 XAP 包并通过 ASan/UBSan。回归覆盖点击、投喂、成长恢复、指令与绘图预算、错误包及旧槽回退、USB 分块与拒绝、已授权代次的收发和回收。回放使用的是宿主存档、控制台和 RTC 替身。
- Linux 上 `bash tools/check.sh` 通过，包含 1,306 个 Python unittest 用例和 C 回放、覆盖率及校验脚本。
- CoreS3-Lite ili9342c 用 ESP-IDF 6.1.1（`051e4c4eb20346e043cdd47bc388fde75ff8af63`）构建 `2.1.2+build.172`。本地候选状态为 `BUILD_VERIFIED_HIL_PENDING`。应用 BIN SHA-256 为 `aa16105c57ebb1d8bb926d05c147b1cf16fc3fb61c2150d0724f5a38f3e68ecb`。源码工作区含 build.164 和本轮未提交改动。
- ELF 对照 build.164，应用 BIN 增加 9,360 字节，内部 `.dram0.bss` 增加 6,704 字节（92,032 → 98,736）。`.dram0.data`、`.iram0.text` 和外部 `.ext_ram.bss` 大小相同。这是构建占用，存档任务等运行时分配与实际剩余堆等上板实测。
- 事项 e371 对 USB 21201 写入 build.172，应用、分区表和 OTA 数据校验通过。ILI9342C／320×240 UI 初始化后，Wi-Fi 启动阶段发生 Core 0 Cache error。已回退 21201 至 build.164，按整段应用区校验并复核 Wi-Fi、绑定及 AQP1。USB 31201 仅备份与读验。两板最终为 build.164／ota_0，API 与 MQTT 在线。
- 两包尚未在设备安装。离线重启、断电恢复、实物触控、双板到访语音及投喂和性能对照均待测试。 本机证据见 `.local/diagnostics/script-app-hil/report.md`。
- build.173 使用 ESP-IDF 6.1.1 构建，Linux 全量回归和 ELF 检查通过，应用 SHA-256 为 `96c23528c0d6d6ac33fac1faae0df1f3de8210d6c2cf679fd8499f5d364b892f`。build.172 的旧挂钩及其中的 Flash 访问已由 ELF 证实，首板崩溃根因仍待确认。 本机候选差异见 `.local/diagnostics/script-app-cache/report.md`。
- 事项 e389 对 21201 首板实测 build.173，三次软件重启均完成 ILI9342C 初始化并恢复 API/MQTT，第三次联网后观察 60 秒未见再次重启或 Cache error。电脑 USB 安装器在发送方块包前的版本握手失败。已验证回退至 build.164，配网、绑定和原生成长值一致，板上无 XAP 缓存记录。31201 本轮未操作。离线、坏包、脚本性能和触控语音待测。 本机首板报告见 `.local/diagnostics/script-app-cache/e389-report.md`。

- e389 的原 build.173 在 21201 复测，通过三次软件重启和联网冒烟。USB 打开阶段的私有原始字节记录到 ESP32-S3 的 `USB_UART_CHIP_RESET`，安装器同步超时且尚未发送包。21201 已校验回退至 build.164，配网、绑定及成长值一致，无 XAP 缓存。新补的同步恢复通过宿主 PTY，待实板复验。31201 本轮未操作。

- e389 的原 build.173 第三次首板实测接受两包，主动断网后两包仍可从缓存运行，软件重启后恢复联网与两包运行。坏包被 `ESP_ERR_INVALID_CRC` 拒绝，鱼缸仍从第 1 代打开。NVS 读验两包字节和摘要相符。性能采样停在 `script-app native` 返回 `ESP_ERR_TIMEOUT`，未重发，随后将首板及其试验缓存恢复到测前状态。本机取证见 `.local/diagnostics/script-app-hil-3/report.md`。

- e389 的同板性能复测先取得 60.109836 秒原生空闲基线，刷新间隔 p50／p95 为 45／60 ms，最大 80.731 ms。鱼缸包随后安装并打开，但稳定期记录到 `stopped aquarm after step quota`，未进入脚本采样窗。已核对回退 build.164 并清除试验缓存。本机证据见 `.local/diagnostics/script-app-perf/report.md`。

- build.175 使用同一份方块和鱼缸包，保留 1,500 µs 墙钟上限并记录结构预算、墙钟及 CPU 可用性。单次墙钟到期丢帧，连续三次才回退。已用 ESP-IDF 6.1.1 本地构建，未刷板。build.173 实板停止原因仍未确认。候选与首板复测计划见本机 `.local/diagnostics/script-app-budget/report.md`。

- e404 用 build.175 仅在 21201 完成原生与脚本各 60 秒空闲窗。脚本记录 6 次墙钟丢帧、无三连发停止，双向模式切换完成。附加坏包测试在传输阶段超时，未发安装命令。已校验恢复 build.164、原存档及空试验缓存，串口释放。CPU 和通话音频没有本轮测量。证据见本机 `.local/diagnostics/script-app-budget-hil/report.md`。
