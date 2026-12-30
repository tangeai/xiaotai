# BR28 最小启动工程

这个共享工程使用原厂启动代码、双核调度和调试串口，在 `app_core` 任务内注册单调时钟采样、启动日志并采样片内堆。适用于离线核对启动路径和资源预算。[ACE86S Baseboard V3](../../../boards/byle/ace86s-baseboard-v3/README.md) 使用这个诊断入口。它不包含配网、应用会话、音频或升级服务。

启动诊断在日志任务就绪后，用局部缓冲区将一条合成的 A040 帧分成两段交给接收器，检查只能取出一次。此步骤不启用无线服务，不写入凭据。离线链接会检查入口到接收器的直接调用，实际执行结果仍待实板确认。

随后用原厂环形缓冲区和两条合成 A1 帧检查 BK7238 UART 发送前的错峰判断。诊断临时申请 272 字节片内缓冲，返回前释放。链接检查要求 `app_main` 实际调用两项自检。诊断没有启动 Wi-Fi 模组、执行 DMA 或接管原厂发送任务。

发送任务须在取数前提供当前连接、准确字节位置及已提交数据报的可信标记。仅当队列中只有一条 257–384 字节的匹配帧、校验通过、发送和入队距今均不足 15 ms、距上一条有效 A1 完成不足 5 ms 时，才建议让出一个系统节拍。重新取数前须再检查就绪信号。无标记时直接放行。实际任务接入、单次让出的耗时与串口间隔仍需验证。

## 主机配置检查

从仓库根目录执行。构建预览默认选择 `voice-companion`，不需要原厂工具链。

```sh
python3 -B tools/build.py --board ace86s-baseboard-v3 --dry-run
python3 -B tools/generate_3_0_config.py --board boards/byle/ace86s-baseboard-v3/board.json --product products/voice-companion/product.json --out build/ace86s-config
```

第二条命令单独生成配置。诊断链接会在自己的暂存目录重新生成，只有启动入口使用该目录的生成头。
入口检查单键数量、低有效与上拉配置，并在堆统计日志中输出板卡和产品 ID。生成的组件清单描述产品选择，
诊断 ELF 仍使用最小源文件集，板级操作表仅提供身份信息。运行时外设能力和完整产品链接须另行验证。

## Windows 离线链接

使用 Python 3.12、Git 和 [百里端口说明](../../../port/byle/README.md) 中的 ByleStudio 1.1.15。按该说明校验安装包，在 PowerShell 中设置 `BYLE_PI32_DIR` 指向安装的 `pi32` 目录。`BYLE_SDK_DIR` 指向包含[锁定提交](../../../third_party/byle-sdk.pin)的本地原厂 Git 仓库。请为临时归档和头文件预留至少 3 GiB 空间。

从仓库根目录执行，输出目录必须尚不存在。

```powershell
python -B tools/build.py --board ace86s-baseboard-v3 --out ../br28-boot
```

脚本只读取 SDK 固定提交，校验归档 SHA-256 后在临时目录取出所需文件。用同一配置生成 `sdk.ld` 和 `sdk.used`，再执行 pi32v2-r3 LTO 链接。链接器使用原厂 ROM 地址表、CPU 和系统库，以及电源管理需要的射频恢复实现。蓝牙业务未启动。脚本不运行原厂 Makefile、后处理、打包或下载命令。

对象按来源和相对路径分目录保存。链接与入口校验在临时目录完成，全部通过后才将整组产物移入指定目录。已有输出不会被覆盖。仅在命令退出 0 且生成 `budget.json` 后使用结果。可用 `boot.map`、`boot.nm` 和 `boot.asm` 复查入口、原厂任务、采样注册和日志调用。脚本会拒绝回退到 SDK 弱入口、漏注册采样或注册晚于日志任务创建的 ELF。构建目录包含本机路径和原厂代码，请留在本地。

可使用同一环境执行离线回归。该命令在临时目录用真实工具链验证上述失败路径、任务表异常、同名源文件和已有输出保护。

```powershell
python -B firmware/byle/app/check_link.py -v
```

### 独立 BLE GATT 注册检查

```powershell
python -B firmware/byle/app/check_gatt.py
```

沿用上述工具链和 SDK 环境。脚本编译独立的单连接 ATT 服务端，核对原厂注册参数、LTO 局部链接中的查询入口、四个操作槽及收发调用。另一次链接保留全部 GATT 对象并关闭查询，检查器须拒绝这条路径。脚本不启动无线电。默认启动工程仍关闭 BLE。

仅在独占 BTstack 服务端的工程中，将 `gpio.c`、`ble_gatt.c` 和 `ble_rx.c` 一起编译，并为芯片查询启用 `XIAOTAI_BYLE_BLE_PROVISION=1`。查询 `XIAOTAI_CHIP_BLE_PROVISION` 得到单实例操作表。未选中或 SDK 缺少 LE 服务端时返回空。

在常驻 BTstack 任务中，协议栈和定时器就绪后、广播前调用 `open`，不得同时安装原厂默认接收回调。ATT 和 HCI 注册跟随任务终身。所有回调及 `reply`、`close` 都由该任务执行。回调跨任务会禁用路由，仅允许原任务清理。关闭会话会删除定时器并清除路由，重开后需要新连接。

同一句柄由调用方串行使用。BTstack 任务可用 `receive(..., 0)` 轮询。若需要阻塞等待，请将接收放在工作任务，避免阻断事件派发。BTstack 任务在无帧可取时请求阻塞会得到 `INVALID_STATE`。BR28 的调度节拍为 10 ms。每次唤醒先检查会话状态和已到达的完整请求。会话关闭或派发故障返回 `INVALID_STATE`，已有完整请求时在本次调用中交付。仅在会话有效、仍无帧且等待预算耗尽时返回 `TIMEOUT`，失败不改写输出。取走后端口擦除内部缓冲，调用方须及时清除自己的副本。

服务 A039 接收 A040 普通写入。未完成帧在分片间隔达到 2 秒后失效，空闲时由 100 毫秒任务定时器检查。ATT 写响应只确认本次写入。上层确认新连接、DHCP 和凭据保存结果后调用 `reply`，端口向原订阅连接的 A042 提交 B003 最终结果。成功用 `ACCEPTED`，失败用 `REJECTED`。每次只尝试一次，提交成功即消费请求 ID，手机是否收到仍需另验。通知提交失败保留请求，断连后旧 ID 返回 `NOT_FOUND`。端口不负责联网或存储。真实任务派发、手机互通和无线栈资源水位待实板验证。

## 预算与验证范围

- 原厂定时器初始化后，`app_main` 先调用 `byle_time_init()` 注册每小时采样，延续 32 位 tick 回绕前后的计时。注册失败时仅打印 `BR28 boot: time sampler unavailable` 并返回，不启动日志任务。低功耗下允许延后采样，实际间隔需小于计数器半周期。

- `budget.json` 记录文件摘要、入口和链接时字节数。`static_span` 是可用 RAM 起点到堆起点的跨度，包含对齐、MMU、双核中断栈及静态回收任务栈。`cpu0_irq` 和 `cpu1_irq` 是 `irq_stack` 的分项。`heap` 是启动分配前的链接空间。
- `sdk_tasks` 从最终 ELF 的 `task_info_table` 读取原厂任务的栈请求（`stack_bytes`）和队列请求（`queue_bytes`）。栈深度从 32 位字换算为字节，队列长度原本就是字节。当前 `app_core`、`sys_event`、`systimer` 分别请求 6144、1024、512 字节栈，只有 `app_core` 请求 1024 字节队列。
- 最小配置要求这三个名称各出现一次，并有空指针结束项。原厂按名称查表，缺项可能触发复位。脚本要求非零栈按 128 字节页对齐，队列按 4 字节对齐，`app_core` 的消息循环需要非空队列。增加原厂任务时需同步核对启动调用与任务表。
- 这些数值只描述原厂任务表中的请求量。日志任务另申请 2048 字节片内栈，回收任务的 2048 字节栈已计入 BSS。任务控制块、分配器开销和实际栈水位需另行测量。
- 当前控制台配置为 UART0 TX（PA6，115200），未启用接收。待核实实际底板接线、启动与双核调度。预期串口行包含 `BR28 minimal heap_free=… heap_min=…`，分别为采样时可用堆和原厂记录的最低可用堆。任务栈高水位需另行采集，端口当前返回 0 表示不可用。

**不要烧录 `boot.elf`。** 该文件只供链接分析。工程未启用小钛 KV 写入，原厂启动仍会初始化内部文件系统和 syscfg。VM 恢复路径可能改写闪存。分区、已有数据保护、下载范围和授权均需独立核对。

## 只读核对 Flash 布局

`check_flash.py` 仅比较单 Bank 参考布局。它校验 `budget.json` 中登记的 SDK 和 ELF 摘要，用已校验的 pi32 工具读取节表和符号，检查 `.text`、`.data`、`.data_code` 的复制顺序和长度。链接入口 `0x06000120` 是 CPU 地址，不能据此指定物理写入偏移。只有链接产物时，脚本会显示三段总字节数并因证据不足返回非零。

```powershell
python -B firmware/byle/app/test_flash.py -v
python -B firmware/byle/app/check_flash.py --build ../br28-boot --config $env:BYLE_FLASH_CONFIG --assets $env:BYLE_ASSETS --flash-bytes $env:BYLE_FLASH_BYTES --erase-bytes $env:BYLE_ERASE_BYTES
```

- `BYLE_FLASH_CONFIG` 指向保留的原厂 `flash_config.ini`，`BYLE_ASSETS` 指向对应的 SDK 资源根。只统计 `byletools/` 下的 `cfg_tool.bin`、`p11_code.bin`、`otafiles/nor_ota.bin` 和 `apps/bylesdk/byle_kws_app/kwsA_source/kwstone.cfg`。与三段长度相加，按参考脚本拒绝对齐前总数达到 `0x2C9000` 的情况。该估算不含引导头、工具附加数据或实际擦除范围。
- 容量与擦除单位须来自待核对设备的独立证据，以字节填写。脚本仅接受与参考配置一致的 4 MiB 和 4 KiB 扇区，无法探测芯片。VM 内部还存在以 256 字节为步长的擦除分支，不能推断下载器的实际擦除方式。
- 依据 [Build 31 打包说明](https://github.com/tangeai/xiaotai/blob/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5/third_party/README.md) 与同版本离线模板，以下范围均为左闭右开。配置中 `VM_LEN` 的 32 KiB 是最小值，整段保留区都应保护。

| 范围 | 核对依据 |
| --- | --- |
| `[0, 0x2C9000)` | 仅为载荷上限。引导、程序、资源、升级文件的实际映射须另查打包回执 |
| `[0x2C9000, 0x3F9000)` | VM 与 syscfg 保护范围，不代表有效记录长度 |
| `[0x3F9000, 0x3FD000)` | KWSRESIF 资源 |
| `[0x3FE000, 0x3FF000)` | BTIF 保留区 |
| `[0x3FD000, 0x3FE000)` 和 `[0x3FF000, 0x400000)` | 用途未确认，整页保护 |

构建检查返回 0 仅说明上述数字一致。原厂 `cpu/download_byle.c` 在当前最小配置下仍选择双 Bank、动态 VM 地址及 `-format vm`，不能直接执行。即使未配置小钛 KV，原厂初始化也可能因 VM 标记异常或恢复需要改写闪存。确认实际布局、启动写入行为和可恢复备份前，禁止打包下载或擦写。

### 核对历史擦除记录

将同一次运行中以下三行单独保存为 UTF-8 文本，用 `python -B firmware/byle/app/check_flash.py --history history.txt` 核对。不要复制整份日志、命令行或设备信息。示例为单 Bank 的历史数值。

```text
FLASH_BIN_SIZE=0x26C000
FLASH_NEED_SIZE=0x3FF000
ERASE MODE=vm
```

此入口不读取 ELF、SDK 或设备，也不接受构建参数。它对照参考布局检查镜像末端、4 KiB 对齐和 BTIF 末端，报告镜像到 VM 的间隔。示例间隔为 372 KiB，用途未经确认。两项大小都不能确定下载器的实际擦写范围。

- 退出码 1 表示识别到 `vm` 或 `all` 擦除风险。关闭全片擦除仍可能擦除 VM。
- 退出码 2 表示记录缺失、重复、有额外字段、大小不符或擦除策略未知。此入口没有可批准写入的模式，也无法证明历史设备实际执行了擦除。

### 核对构建配置

`--build` 模式仍接受原厂脚本仅含串口等参数的系统段。若 `[SYS_CFG_PARAM]` 含下列五项中的任一项，须完整匹配 `CHIP_NAME=JL701N`、`PID=byleF3`、`ENTRY=0x6000120`、`FORCE_4K_ALIGN=YES` 和 `FLASH_WRITE_PROTECT=YES`。保留区的 `ADR`、`LEN`、`OPT` 均需显式提供。对齐与写保护配置不能替代实物擦除粒度和数据保留证据。
