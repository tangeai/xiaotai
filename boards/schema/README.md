# 板级契约与诊断

`board.schema.json` 使用 JSON Schema Draft 2020-12。旧版清单沿用版本 1 的交互字段，版本 2 把产品选择留给 `product.json`。板级事实的依据仍是原理图、Hardware IR 和探测报告。

## 校验草稿

在仓库根目录运行以下命令。只有严格校验模式需要 Python 的 `jsonschema` 包。

```sh
python3 -m pip install 'jsonschema>=4.10,<5'
python3 tools/build.py --validate-only boards/xmini/c3-v3-v3/board.json --format json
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
- `wiring.hooks` 声明相邻 `board_hooks.c` 提供的钩子。可选 `init`、`amp`、`camera_power`，分别用于 I2C 就绪后的初始化、功放控制和 DVP 摄像头供电。使用 `amp` 时 `amp_pin` 须为 -1。

## 查询硬件目录

[器件目录](devices.json) 按 [接线工厂](../../tools/firmware/board_wiring.py) 的驱动名索引。先按 `targets` 和 `role` 筛选，再按 `buses` 查询板级 Schema 中对应的总线引脚。器件自有引脚与参数分开列出。`sdk_components` 记录直接相关的 SDK 组件，来源见 [驱动](../../hal/drivers/CMakeLists.txt)、[摄像头](../../hal/drivers/camera/CMakeLists.txt) 和 [协处理器](../../hal/drivers/hosted/CMakeLists.txt) 的构建配置。

[芯片目录](chips.json) 覆盖当前接线工厂支持的四款 ESP 芯片。每项的 `sources` 指向厂商 GPIO 和原理图指南。`matrix` 列出物理 GPIO 可路由的数字功能，`adc` 单列模拟输入。选脚时排除 `flash`、`psram`、`strapping`。若 Flash 或 PSRAM 使用八线模式，还需排除 `octal_memory`。仅在确认两者均不用八线时写 `resources.octal_memory: false` 释放这些脚。

`documented_straps` 只保留 [Xmini-C3](../xmini/c3-v3-v3/README.md) 和 [微雪 P4](../waveshare/p4-rev3-v3/README.md) 已有的启动脚用途。芯片、板 ID、字段路径和脚号须同时匹配，仍检查重复占用。选脚还需核对实际模组引出和板级电路。
