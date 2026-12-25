# BR28 最小启动工程

这个共享工程使用原厂启动代码、双核调度和调试串口，在 `app_core` 任务内注册单调时钟采样、启动日志并采样片内堆。适用于离线核对启动路径和资源预算。未注册板卡，不包含配网、应用会话、音频或升级服务。

## Windows 离线链接

使用 Python 3.12、Git 和 [百里端口说明](../../../port/byle/README.md) 中的 ByleStudio 1.1.15。按该说明校验安装包，在 PowerShell 中设置 `BYLE_PI32_DIR` 指向安装的 `pi32` 目录。`BYLE_SDK_DIR` 指向包含[锁定提交](../../../third_party/byle-sdk.pin)的本地原厂 Git 仓库。请为临时归档和头文件预留至少 3 GiB 空间。

从仓库根目录执行，输出目录必须尚不存在。

```powershell
python -B firmware/byle/app/link.py --sdk $env:BYLE_SDK_DIR --out ../br28-boot
```

脚本只读取 SDK 固定提交，校验归档 SHA-256 后在临时目录取出所需文件。用同一配置生成 `sdk.ld` 和 `sdk.used`，再执行 pi32v2-r3 LTO 链接。链接器使用原厂 ROM 地址表、CPU 和系统库，以及电源管理需要的射频恢复实现。蓝牙业务未启动。脚本不运行原厂 Makefile、后处理、打包或下载命令。

对象按来源和相对路径分目录保存。链接与入口校验在临时目录完成，全部通过后才将整组产物移入指定目录。已有输出不会被覆盖。仅在命令退出 0 且生成 `budget.json` 后使用结果。可用 `boot.map`、`boot.nm` 和 `boot.asm` 复查入口、原厂任务、采样注册和日志调用。脚本会拒绝回退到 SDK 弱入口、漏注册采样或注册晚于日志任务创建的 ELF。构建目录包含本机路径和原厂代码，请留在本地。

可使用同一环境执行离线回归。该命令在临时目录用真实工具链验证上述失败路径、同名源文件和已有输出保护。

```powershell
python -B firmware/byle/app/check_link.py -v
```

## 预算与验证范围

- 原厂定时器初始化后，`app_main` 先调用 `byle_time_init()` 注册每小时采样，延续 32 位 tick 回绕前后的计时。注册失败时仅打印 `BR28 boot: time sampler unavailable` 并返回，不启动日志任务。低功耗下允许延后采样，实际间隔需小于计数器半周期。

- `budget.json` 记录文件摘要、入口和链接时字节数。`static_span` 是可用 RAM 起点到堆起点的跨度，包含对齐、MMU、双核中断栈及静态回收任务栈。`cpu0_irq` 和 `cpu1_irq` 是 `irq_stack` 的分项。`heap` 是启动分配前的链接空间。
- `app_core`、`sys_event`、`systimer` 分别请求 1536、256、128 个 32 位栈字。日志任务另申请 2048 字节片内栈，回收任务的 2048 字节栈已计入 BSS。任务控制块、队列和分配器开销需实测。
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

检查返回 0 仅说明上述数字一致。原厂 `cpu/download_byle.c` 在当前最小配置下仍选择双 Bank、动态 VM 地址及 `-format vm`，不能直接执行。即使未配置小钛 KV，原厂初始化也可能因 VM 标记异常或恢复需要改写闪存。确认实际布局、启动写入行为和可恢复备份前，禁止打包下载或擦写。
