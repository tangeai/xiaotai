# BR28 最小启动工程

这个共享工程使用原厂启动代码、双核调度和调试串口，在 `app_core` 任务内启动日志并采样片内堆。适用于离线核对启动路径和资源预算。未注册板卡，不包含配网、应用会话、音频或升级服务。

## Windows 离线链接

使用 Python 3.12、Git 和 [百里端口说明](../../../port/byle/README.md) 中的 ByleStudio 1.1.15。按该说明校验安装包，在 PowerShell 中设置 `BYLE_PI32_DIR` 指向安装的 `pi32` 目录。`BYLE_SDK_DIR` 指向包含[锁定提交](../../../third_party/byle-sdk.pin)的本地原厂 Git 仓库。请为临时归档和头文件预留至少 3 GiB 空间。

从仓库根目录执行，输出目录必须尚不存在。

```powershell
python -B firmware/byle/app/link.py --sdk $env:BYLE_SDK_DIR --out ../br28-boot
```

脚本只读取 SDK 固定提交，校验归档 SHA-256 后在临时目录取出所需文件。用同一配置生成 `sdk.ld` 和 `sdk.used`，再执行 pi32v2-r3 LTO 链接。链接器使用原厂 ROM 地址表、CPU 和系统库，以及电源管理需要的射频恢复实现。蓝牙业务未启动。脚本不运行原厂 Makefile、后处理、打包或下载命令。

仅在命令退出 0 且生成 `budget.json` 后使用结果。可用 `boot.map`、`boot.nm` 和 `boot.asm` 复查入口、原厂任务和日志调用。SDK 的默认应用入口是弱符号，脚本会拒绝缺少应用启动调用的 ELF。构建目录包含本机路径和原厂代码，请留在本地。

## 预算与验证范围

- `budget.json` 记录文件摘要、入口和链接时字节数。`static_span` 是可用 RAM 起点到堆起点的跨度，包含对齐、MMU、双核中断栈及静态回收任务栈。`cpu0_irq` 和 `cpu1_irq` 是 `irq_stack` 的分项。`heap` 是启动分配前的链接空间。
- `app_core`、`sys_event`、`systimer` 分别请求 1536、256、128 个 32 位栈字。日志任务另申请 2048 字节片内栈，回收任务的 2048 字节栈已计入 BSS。任务控制块、队列和分配器开销需实测。
- 当前控制台配置为 UART0 TX（PA6，115200），未启用接收。待核实实际底板接线、启动与双核调度。预期串口行包含 `BR28 minimal heap_free=… heap_min=…`，分别为采样时可用堆和原厂记录的最低可用堆。任务栈高水位需另行采集，端口当前返回 0 表示不可用。

**不要烧录 `boot.elf`。** 该文件只供链接分析。工程未启用小钛 KV 写入，原厂启动仍会初始化内部文件系统和 syscfg。VM 恢复路径可能改写闪存。分区、已有数据保护、下载范围和授权均需独立核对。
