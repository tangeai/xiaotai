# 新增小钛 XAP1 应用开发指南

从一个点哪儿就移到哪儿的方块开始。第 1 至 4 步可在电脑上离线完成，包括用伪终端复测 USB 安装器。第 5 步起需要一台已运行对应脚本候选、获准用于测试的 CoreS3-Lite。

**当前两台 CoreS3-Lite 均运行正式使用的原生 `2.1.2+build.176`，其镜像关闭了脚本运行时。** 在这版上完成主机步骤即可。设备通过 HTTPS 接收应用仍是规划，现有 `fetch` 只供电脑从 HTTPS 取包并校验摘要。 [当前设备状态](12-current-status-and-rtc-apps.md) · [脚本候选与实板记录](13-script-app-candidate.md)

## 1. 放置源码，选定应用标识和能力

从包含 XAP1 候选源码的仓库根目录操作。每个应用以一份 JSON 描述场景，编译工具在 `tools/script_app.py`，样例源文件在 `product/script_apps/`，生成包和串口记录放到本地目录。

```text
product/script_apps/
  blocks.json                 方块，独立本地页
  aquarium.json               鱼缸，现有鱼缸页的脚本样例
.local/diagnostics/xap-guide/
  blocks.json                 教程的工作副本
  blocks.xap                  编译产物
  SHA256SUMS                  包摘要
  blocks.console.txt          离线生成的串口命令
```

应用 ID 必须是六个 ASCII 小写字母。示例用 `blocks`。新应用取一个本项目中尚未使用的 ID，同一应用升级且存档兼容时沿用其 ID。公开给试用者时，在随包说明中记录 ID、XAP1 格式、测试过的候选固件完整版本、安装入口和所需能力。方块需要显示和点击，走 `local`，无需联网、联系人、话筒或对端数据。

当前 JSON 使用 `id`、可选的 `registers` 和 `scene`，能力说明写在文档中。入口由安装时的 `--route` 选择。每个入口只有一份当前可用的包，另有一槽供启动时恢复，两个入口共用一套运行时。测试板已有 `local` 包时，先保留可重装的原包及其摘要。

## 2. 写最小点击逻辑

先复制样例。也可把下方完整 JSON 保存为同一路径。

```bash
work=.local/diagnostics/xap-guide
mkdir -p "$work"
cp product/script_apps/blocks.json "$work/blocks.json"
```

```json
{
  "id": "blocks",
  "registers": {
    "blockX": 4,
    "blockY": 5,
    "started": 6,
    "zero": 7,
    "sx": 20,
    "sy": 21,
    "sw": 22,
    "sh": 23
  },
  "scene": [
    ["ifeq", "started", "zero", "initial"],
    ["jump", "touch"],
    "initial",
    ["set", "started", 1],
    ["set", "blockX", 24],
    ["set", "blockY", 24],
    "touch",
    ["iflt", "x", "zero", "paint"],
    ["copy", "blockX", "x"],
    ["copy", "blockY", "y"],
    "paint",
    ["set", "sx", 0],
    ["set", "sy", 0],
    ["set", "sw", 304],
    ["set", "sh", 192],
    ["rect", "sx", "0x122033"],
    ["copy", "sx", "blockX"],
    ["copy", "sy", "blockY"],
    ["set", "sw", 24],
    ["set", "sh", 24],
    ["rect", "sx", "0xffc857"]
  ]
}
```

1. 首帧把方块左上角放在 `(24,24)`。之后一帧有点击就复制画布坐标 `x, y`，没有新点击时 `x, y` 为 `-1`，直接跳到绘图并沿用上次坐标。
2. `rect` 从指定寄存器起顺序读取四个整数作为 `x, y, w, h`，颜色为 `0xRRGGBB`。先画 304×192 背景，再画 24×24 方块。靠近右边或底边时，超出画布的部分由宿主裁剪。
3. 下一帧从 `scene` 开头重新执行。字符串是分支标签，只能向后文的标签跳转。方块的坐标在 `r4/r5`，只在本次打开期间保留，离页重开回到初始位置。

## 3. 打包并离线校验

以下命令使用步骤 2 的 `work`。打包输出摘要，独立用 `shasum` 逐字节核对，再用 `console` 校验文件头、长度范围和摘要并生成安装命令。

```bash
digest="$(python3 tools/script_app.py build "$work/blocks.json" "$work/blocks.xap")" &&
printf '%s  blocks.xap\n' "$digest" > "$work/SHA256SUMS" &&
(cd "$work" && shasum -a 256 -c SHA256SUMS) &&
python3 tools/script_app.py console "$work/blocks.xap" "$digest" --route local > "$work/blocks.console.txt"
wc -c "$work/blocks.xap"
```

原样例为 **156 字节**，摘要是 `8151a9197b93122c12a56203186afc98ea7fa6fd077130c8f31169e185790897`，校验显示 `blocks.xap: OK`。生成的文本从 `script-app begin local` 和摘要开始，随后是带连续字节偏移的 `append`，以 `script-app install` 结束。此处只生成文本。实际 USB 传输使用后文带版本握手的安装器，它每次只发送 20 字节的包数据，并逐条等回执。

自编时可用编译输出核对文件。接收他人包时，从可信交付记录单独取得期望摘要。指令是否合法、能否在预算内跑完还要用下一步的解释器检查。

## 4. 运行主机测试

需要 Python 3 和支持 AddressSanitizer、UndefinedBehaviorSanitizer 的 C 编译器。要覆盖安装器命令行和原始收发记录，使用已有 `pyserial` 的 Python 环境，例如 ESP-IDF 的 Python 环境。

先用实际生成的包运行现有 C 回放。它会从空状态打开方块，注入点击 `(121,47)` 并断言第二个图元移到该坐标，还会打开鱼缸包做对照。

```bash
python3 tools/script_app.py build product/script_apps/aquarium.json "$work/aquarium.xap" &&
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I product/include product/src/xiaotai_script_app.c product/tests/test_script_app.c \
  -o "$work/test-script-app" &&
"$work/test-script-app" "$work/blocks.xap" "$work/aquarium.xap"
```

再运行 XAP 回归，覆盖双槽选择、预算和回退、已授权代次的对端消息、离线打开，以及伪终端上的准确版本和回执匹配。

```bash
python3 tools/tests/test_script_app.py -v
```

写第二个应用时，用相同 `xap_open` 和 `xap_step` 接口给实际新包注入连续的无输入和点击帧，断言输出图元和状态。若使用存档，测试只带回前四个寄存器后重开。若使用对端数据，测试错误 ID、断开和旧代次。提交行为改动前运行 `bash tools/check.sh`。 [现有 C 回放](../../../product/tests/test_script_app.c) · [测试要求](../../../tests/README.md)

## 5. 精确核对候选固件后用 USB 安装

1. 从测试候选交付记录核对目标板型、变体和完整固件身份。该镜像须编译启用 `CONFIG_STARTER_SCRIPT_APP`，且板上实际启动的是该镜像。已有候选目录时，按其 `SHA256SUMS` 核验产物。当前两台原生 build.176 不走此流程。
2. 在测试板的应用串口先执行 `version` 与 `help`。核对 `Firmware: version=… built=… elf-sha256=…` 里的版本和构建身份，确认帮助列出 `script-app`。若缺少命令或版本不一致，停在这里。退出目标应用页，关闭串口监视器，仅由安装器占用端口。 [串口连接方式](../../development/SERIAL_COMMANDS.md)
3. 从已核验的候选记录填写下面的完整版本（包括 `+build.N`），输入实际设备端口。确认「打包并离线校验」一节的包校验已通过，再运行安装命令。

```bash
printf '%s\n' '输入已核验候选的完整固件版本'
read -r firmware
printf '%s\n' '输入测试板 USB 串口设备路径'
read -r port
python3 tools/script_app.py install-usb "$work/blocks.xap" "$digest" \
  --route local --port "$port" --firmware "$firmware"
```

安装器先校验本机包，再同步串口，要求本次 `version` 返回完整身份行且版本字段与 `--firmware` 完全相等，之后才发送包。板上校验结构和摘要，并以空状态试跑首帧。成功才把包写进该入口的另一 NVS（非易失存储）槽。安装器报告 `installed` 后，仍应按下一步读回运行状态。

## 6. 打开、验证、停用和回退

安装器退出后重新连接串口。让设备处于待机，输入下列命令。方块页可以离线运行。

```text
script-app open
script-app status
```

屏幕应出现「本地应用」，串口应有 `opened blocks slot=… generation=…`，状态应有 `active=1 id=blocks`，`steps` 随时间增加。点击画布中两个相隔的位置，确认两次移动，然后点左上返回，再查状态，应为 `active=0`。如验收重启恢复，用测试板重启后再执行 `script-app open`，应能从缓存打开；方块从 `(24,24)` 开始。

- **暂时停用。** 方块离页即停止，包仍留在缓存。鱼缸入口用 `script-app native` 切回原生画面，看到 `script-switch mode=native result=applied` 后确认屏幕；需要再启用时执行 `script-app companion`。这是本次开机的模式切换。鱼缸脚本用 `companion` 安装后，在鱼缸页走现有的到访宿主；`script-app open-companion` 只是在独立页离线试画该槽的包。
- **回退已安装包。** 离开相应页面，将留存的旧包按同一版本门禁重新安装到原入口。启动时按代次选择最新且校验通过的槽，最新槽损坏时才自动选旧的有效槽。运行超限停用后，独立页回到菜单，鱼缸页恢复原生画面，本次启动内该代不得再打开。当前控制台没有手动选槽或卸载命令，回退包不会自动恢复对应的历史存档。
- **区分包和进度。** 脚本存档按入口存一组 ID 和 `r0` 至 `r3` 四个有符号整数，打开时只恢复 ID 相同的记录。后台约每 5 秒最多写一次，离页会提交待保存改动。持续兼容同一 ID 时应保留这四个值的含义。原生鱼缸 AQP1 进度独立保存。

## 7. 按症状排查

| 现象 | 核对及处理 |
| --- | --- |
| `SHA-256 mismatch` | 先对照独立取得的摘要核对包和路径。取回正确文件后再安装。 |
| 无 `script-app` 或版本不匹配 | 检查当前应用串口、候选固件身份和运行时配置。保留 `version` 和 `help` 输出。 |
| 同步超时、短写或 `append` 被拒 | 核对端口是否被其他进程占用、串口日志是否有 USB 复位及上一条完整回显。工具遇到明确的 USB reset 记录会在版本查询前尝试恢复同步一次。 |
| 已发 `install` 但未收到回执 | 先打开对应入口，结合 `opened` 日志中的应用 ID、槽、代次和 `script-app status` 判断是否已切换。重装同 ID 时尤其要看代次。确认未提交且版本相符，再从 `begin` 重试。 |
| `ESP_ERR_INVALID_CRC` 或 `ESP_ERR_INVALID_ARG` | 前者可来自设备摘要或结构校验，后者可来自传输参数或空状态试跑。看拒绝发生在哪一步，检查包来源、偏移和 `install-rejected` 原因。 |
| `open` 返回 `ESP_ERR_NOT_FOUND` 或 `ESP_ERR_INVALID_STATE` | 确认装入了对应入口、设备在待机、该代未被本次启动禁用。 |
| 画面丢帧或打开后退回菜单 | 看 `script-budget` 和 `stopped` 原因。当前预算版的解释器墙钟上限为 1,500 µs，单次超时保留上一帧，连续三次超时停用，结构预算失败直接停用。宿主绘制和送屏耗时另测。 |

需要抓包时，在安装命令追加 `--capture-dir "$work/usb-run-1"`，每次使用新路径。工具会创建私有目录并保留 `rx.bin` 和 `tx.bin`。记录候选版本、包摘要和失败命令，便于离线复现。

## 给下一种应用复用什么

| 应用类型 | 现有接入方式 |
| --- | --- |
| 本地小游戏、点按练习、互动展示 | 使用和方块一样的 `local` 页。宿主提供 304×192 画布、约 33 ms 更新、点击和四个持久值。JSON 可直接使用 `x`、`y`、`tick`，局部状态存入 `r4` 起的寄存器。 |
| 需要新板或新页面 | 复用纯 C 的 `xap_open`、`xap_step` 和 `xap_step_diagnosed`。设备宿主负责输入、时钟、绘制、存档和页面生命周期。ESP 侧已有 `starter_script_attach`、`starter_script_touch`、`starter_script_step`、`starter_script_draw`、`starter_script_detach`。新增适配需单独验证外设与并发预算。 |
| 在已有鱼缸到访中同步一个值 | 鱼缸宿主通过 `starter_script_channel_t` 提供 `receive`／`send` 回调。脚本读 `connected` 和 `remote`，用 `send` 提交一个有符号 32 位整数。设备联系人、每次到访审批、原 AQV1 握手、语音及退出由原生宿主管理。 |

每包最多 192 条指令、1,548 字节。每帧裁剪后最多 32 个图元，总面积最多两块画布。可修改 `r0` 至 `r23`，输入为只读。脚本可表达有限整数运算和矩形／圆角矩形绘制，文件、任意网络、麦克风和系统操作均由外部宿主管理。 [解释器接口](../../../product/include/xiaotai_script_app.h) · [设备适配接口](../../../platforms/esp-idf/components/starter_product/include/starter_script_app.h) · [编译器指令表](../../../tools/script_app.py)

现有对端路径只在已授权、匹配的鱼缸到访代次激活。`connected` 表示该路径已激活，`remote=-1` 是当前无匹配有效数据时的默认值，应用需为这个含义留出取值。发送每秒最多五次，每次承载一个带应用 ID 的值。拥堵或过期时可丢弃，收发只保留最新数据，旧代次或 ID 不匹配的值不会交给应用。它适合鱼的位置这种可以覆盖的状态。 [鱼缸适配源码](../../../platforms/esp-idf/components/starter_runtime/src/starter_aquarium_script_channel.inc)

双人涂鸦等新应用仍需要独立的应用注册、接通后的应用与版本协商、拖动输入和有界笔画缓冲，以及对笔画结束和清屏的确认、去重、重试、重连与普通语音兼容策略。现有 `local` 页只接点击，也没有对端通道。开发时先用主机双端验证新应用的数据与退出规则，再安排两台脚本候选同时验证实体触控与双向语音。历史记录涵盖单板脚本安装、离线和恢复，以及主机对端消息回放，双板脚本实测仍待完成。 [双人涂鸦设计草案](12-current-status-and-rtc-apps.md#第二个示例--双人涂鸦) · [候选验证范围](13-script-app-candidate.md#当前证据)
