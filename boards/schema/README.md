# 板级契约与诊断

`board.schema.json` 使用 JSON Schema Draft 2020-12。旧版清单沿用版本 1 的交互字段，版本 2 把产品选择留给 `product.json`。板级事实的依据仍是原理图、Hardware IR 和探测报告。

## 校验草稿

在仓库根目录运行以下命令。只有严格校验模式需要 Python 的 `jsonschema` 包。

```sh
python3 -m pip install 'jsonschema>=4.10,<5'
python3 tools/build.py --validate-only boards/xmini/c3-v3/board.json --format json
python3 tools/build.py --validate --json
```

第一条校验命令只读指定清单，无需登记工程。第二条检查全部登记清单，并执行原有的工程和文件检查。原来的 `--validate` 文本输出、构建分发和生成器保持原有行为。单文件校验通过仅表示满足板级契约，工程文件、产品兼容性和实际装配仍由登记表及生成器检查。

标准输出遵循 [errors.schema.json](errors.schema.json)。成功输出 `[]` 并返回 0。失败返回 2，每项的 `path` 是相对 `file` 的 JSON Pointer，空字符串指向整个文件。按 `code` 分类，修正后用同一命令复查。例如把 I2C 的 SCL 和 SDA 都接到 GPIO 1 会得到以下诊断。

```json
[{
  "file": "board.json",
  "code": "PIN_CONFLICT",
  "path": "/wiring/buses/i2c/scl_pin",
  "message": "GPIO 1 is also used by /wiring/buses/i2c/sda_pin.",
  "hint": "Choose an unused non-strapping GPIO outside the memory bus in chips.json."
}]
```

## 版本 2 的硬件字段

- `resources` 中各容量按字节填写。Flash 可选 4、8、16、32、64、128 MiB。容量未知时 Flash 和 PSRAM 用 `null`，内部 RAM 省略 `ram_bytes`。确认没有 PSRAM 时可写 0。
- `resources.reserved_bytes` 可分别声明板级预留的 `flash_bytes`、`psram_bytes`、`ram_bytes`。每类预留不得超过对应容量，未知容量无法保证非零预留。产品启用组件的用量估算、自动分区选择和新字段接入固件生成属于后续工作。
- 无屏时移除 `display` 能力，省略 `peripherals.display` 或只填 `{"presence":"absent"}`。有接线表时同时省略 `wiring.devices.display` 和显示专用总线。当前生成器只装配带屏接线表。
- `wiring.s3.partition_layout` 声明 ESP32-S3 的 Flash 分区，省略时仍是单应用分区。`legacy-dual-ota` 与 2.x 固件的分区表相同：`otadata` 在 0x10000，两个 0x700000 字节的应用槽在 0x20000 和 0x720000，已装 2.x 的板升级时分区表和 `nvs` 位置都不变。只用于 `esp32s3` 且 `resources.flash_bytes` 为 16777216 的板。声明后工程写出这张表，并打开引导程序回滚（`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`）。
- `wiring.hooks` 声明相邻 `board_hooks.c` 提供的钩子。`init` 在 I2C 就绪后执行，`camera_power` 控制 DVP 摄像头供电。`backlight` 仅用于 ILI9342C、ST7789 和 ST7796，使用时 `backlight_pin` 须为 -1，不再填其他 `backlight_*` 参数。
- `amp` 取代功放使能 GPIO，要求 `amp_pin=-1`。`amp_power` 仅供 `es8389` 额外控制功放供电轨，保留使能 GPIO，不能与 `amp` 同用。
- `wiring.devices.audio.driver` 为 `es8389` 时，收发共用一组 I2S 时钟。7 位地址 `address` 固定为 16（0x10），可省略；必填 `mic_gain_db=24` 和非负 GPIO 编号 `amp_pin`。可选 `hooks: ["amp_power"]`。目前仅 Schema 接受该声明，生成器接入前工程校验仍会拒绝。
- ESP32-S3 的 `ili9342c` 使用 SPI LCD 接线。原生尺寸 320×240、RGB565；`swap_xy: true` 时显示尺寸填 240×320。`transfer_pixels` 至少容纳一行。
- ESP32-S3 的 `aw88298` 与 `devices.adc` 中的 ES7210 共用一组 I2S 时钟，不能分开声明收发总线。功放的 7 位地址默认 0x36。`amp_gain_db` 是要补偿的固定功放增益，`mic_gain_db` 是麦克风增益，均须填 0 到 30 的整数。没有独立的 `amp_pin` 或 `amp` 钩子。
- `ili9342c`、`aw88298` 和 `backlight` 当前仅定义接线契约，生成器接入前，工程校验会拒绝这些声明。
- 可选 `wiring.buses.i2c_probe` 用于同一设计的不同接线版本。不声明时保持原接线。当前仅定义清单格式，固件生成尚未接入。
  - `bus` 按 `i2c` 格式声明另一控制器，`addresses` 是非空、不重复的 7 位地址列表（0x08 至 0x77）。
  - 板级初始化先开探测总线，按列表顺序每个地址最多探测一次。首个应答即停止并复用这条总线；仅全部明确无应答（`XIAOTAI_ERR_NOT_FOUND`）才开默认 `i2c`。开总线失败、超时或其他错误直接返回，不推断版本。`init` 钩子接收选中的总线。
  - 仅当应答且声明了 `swap_qspi_clock_reset: true` 时，互换 `qspi.sclk_pin` 和 `display.reset_pin`。两脚都须接线，当前只适用于 `co5300` 屏。
- `migration.legacy_storage` 写明 3.0 之前的固件把绑定和 Wi-Fi 存在哪里，照那一版固件的源码填写，升级后设备才认得原有绑定和网络。仅限 ESP-IDF 板。3.0 默认就能读的存法不用写。
  - `identity`：`layout` 只有 `record`，即 `space` 命名空间里名为 `identity` 的一整条 322 字节记录。3.0 直接沿用这条记录，退回旧固件仍能读到绑定。读不懂时设备不会重新绑定，也不会覆盖它。`fingerprint`（`upper-colon` 或 `lower-colon`）和 `client_prefix` 必须与设备绑定时一致，否则登录可能被拒绝。
  - `wifi`：`layout` 只有 `plain`，即 `space` 命名空间里名为 `wifi` 的一整条 98 字节记录。3.0 只读不写。
- 可选 `wiring.launcher_wifi` 仅用于 `wifi` 驱动。它与旧版的单条 `wifi` 记录不同，启动器分别用两个字符串保存网络名和密码。当前仅定义清单格式，固件生成尚未接入。
  - 只声明分区名 `partition`、命名空间 `namespace` 和两个不同的键名 `keys`（按网络名、密码顺序），不填凭据。各标识只用 1 到 15 个英文字母、数字或下划线。
  - 本机没有网络配置时才可只读回退；读取异常、连接失败不视为配置缺失。未声明时不访问启动器分区。不得写回、外传或打印凭据。

## 百里 BR28 草稿

[ACE86S V3 样本](fixtures/ace86s-br28.json) 供单文件校验使用。它不占用正式板卡路径，也不出现在 `--list-boards` 中。

```sh
python3 tools/build.py --validate-only boards/schema/fixtures/ace86s-br28.json --format json
python3 boards/schema/test_br28.py
```

当前 `byle/br28` 只描述已核对的 ACE86S V3 接法。板表使用版本 2，工程根为 `firmware/byle/app`，只保留默认变体。
`peripherals` 声明单麦、扬声器和一个按键。与 ESP-IDF 的 `wiring` 互斥的 `sdk_managed` 描述厂商 SDK 管理的硬件。

- `audio` 使用集成 ADC、DAC 和 DAC 内部回声参考。
- `network` 指定 BK7238 和 UART。串口路由由 SDK 管理，不推测 TX/RX 引脚。
- `buttons` 使用上拉、低电平有效的 PB1。该键也用于进入下载模式，上电或复位时应松开。

`chips.json` 和 `devices.json` 的 `sdk_managed` 按目标名索引。前者记录平台、芯片和板级启动键证据，后者列出该接法的固定参数。原有 `chips` 和 `devices` 只列已接入接线工厂的目标与驱动。
PB1 为 SDK 符号引脚，当前目录未声明 BR28 的完整 GPIO 路由或存储保留脚。样本的容量为 `null`，T1 仅供草稿校验。正式登记、构建分发和实板资源验证由后续阶段完成。

## Beken BK7258 草稿

[立创 BK7258 v2 样本](fixtures/lckfb-bk7258-v3.json) 与 [觅感 BK7258 v2 样本](fixtures/mgkfb-bk7258-v3.json) 供单文件校验使用，不占用正式板卡路径，也不改变 `--list-boards` 中的存量板表。

```sh
python3 tools/build.py --validate-only boards/schema/fixtures/lckfb-bk7258-v3.json --format json
python3 tools/build.py --validate-only boards/schema/fixtures/mgkfb-bk7258-v3.json --format json
python3 boards/schema/test_bk7258.py
```

BK7258 版本 2 草案统一指向共享工程 `firmware/beken/app`，沿用 `sdk_managed` 描述板级外设差异：

- `touch` 独立于 `display` 声明；无触摸板（如 `mgkfb-bk7258-v3`）不声明 `touch` 能力与 `sdk_managed.touch`，并将 `peripherals.touch` 标为 `absent`。当触摸与 DVP 摄像头共用 `SIM_I2C1`（GPIO42/43）时，`shared_with_camera_sccb` 须为 `true`。
- `mgkfb-bk7258-v3` 双眼 GC9D01 在 `peripherals.display` 中按逻辑画布填写 `320×160`（`count: 2`），单眼物理 `160×160` 与双 QSPI 接线细节放在 `sdk_managed.display`；物理 PSRAM 容量未实测保持 `null`，未核实的硬件回声参考保持 `null`。
- 多按键角色清单（`main`、`volume_up`、`volume_down` 等）放在 `sdk_managed.buttons[]`，不改动通用 `peripherals.buttons` 结构。
- `chips.json` 仅记录仓库已有证据的 GPIO 范围（0..55）、UART0（10/11）、固定 DVP 引脚与 `SIM_I2C0/1`，不臆造未核实的启动脚或存储保留脚表。

## 查询硬件目录

[器件目录](devices.json) 按 [接线工厂](../../tools/firmware/board_wiring.py) 的驱动名索引。先按 `targets` 和 `role` 筛选，再按 `buses` 查询板级 Schema 中对应的总线引脚。器件自有引脚与参数分开列出。`sdk_components` 记录直接相关的 SDK 组件，来源见 [驱动](../../hal/drivers/CMakeLists.txt)、[摄像头](../../hal/drivers/camera/CMakeLists.txt) 和 [协处理器](../../hal/drivers/hosted/CMakeLists.txt) 的构建配置。

[芯片目录](chips.json) 覆盖当前接线工厂支持的五款 ESP 芯片。每项的 `sources` 指向厂商 GPIO 和原理图指南。`matrix` 列出物理 GPIO 可路由的数字功能，`adc` 单列模拟输入。选脚时排除 `flash`、`psram`、`strapping`。若 Flash 或 PSRAM 使用八线模式，还需排除 `octal_memory`。仅在确认两者均不用八线时写 `resources.octal_memory: false` 释放这些脚。

`documented_straps` 登记 [Xmini-C3](../xmini/c3-v3/README.md)、[微雪 P4](../waveshare/esp32-p4-wifi6-touch-lcd-3-5/README.md)、微雪 ESP32-C6-Touch-AMOLED-1.8 V2（[原理图](https://files.waveshare.com/wiki/ESP32-C6-Touch-AMOLED-1.8/ESP32-C6-Touch-AMOLED-1.8-Schematic.pdf)）和立创·实战派 ESP32-S3 V1.0.1（[原理图](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/open-source-hardware/)）已有的启动脚用途。微雪硬件 V3 的引脚不同，不适用 V2 的登记。芯片、板 ID、字段路径和脚号须同时匹配，仍检查重复占用。选脚还需核对实际模组引出和板级电路。

CoreS3-Lite（`m5stack-cores3-lite`）仅登记 GPIO0 接 I2S MCLK、GPIO3 接屏幕 CS、GPIO45 接相机 PCLK、GPIO46 接相机 VSYNC。接线见[硬件记录](../m5stack/cores3-lite/hardware-ir.json)和[原理图与资料来源](../m5stack/cores3-lite/SOURCES.md)。GPIO0 不作按键使用。登记不代表已验证复位时的采样电平或冷启动。

ESP-Mosaico 的登记仅限 GPIO37 作为 I2S BCLK。[核心板 V1.2 原理图](https://dl.espressif.com/AE/Mosaico/SCH_SCH_ESP-Mosaico_CoreBoard_V1_2_1_2026-09-24.pdf) 第 2、4 页与 [V1.0 原理图](https://dl.espressif.com/AE/SCH_SCH_ESP-Mosaico_CoreBoard_V1_0_2026-08-18.pdf) 均将该脚接到 ES8311 的 SCLK。按 [ESP32-S31 数据手册 §3.4](https://documentation.espressif.com/esp32-s31_datasheet_en.pdf#page=36)，该脚在特定 eFuse 配置下选择 JTAG 路由。登记只确认接线，不能证明复位采样电平；需按板版、底板及扩展件核对，板载音频与同组扩展脚不可同时使用。

立创·实战派 `lckfb-szpi-esp32s31` 的 `documented_straps` 依据 V1.3 原理图登记。DEVICE 和 POWER 页显示 GPIO37 接液晶复位输入，屏由 BLDO2 供电，固件须在启动采样后再启用供电。ESP32-S31 页显示 GPIO61 接 BOOT 键，内部上拉，启动时按下拉低可进入下载模式。登记不代表已实测上电波形，GPIO37 的偏置和两脚采样时的电平均待实板确认。
