# 3.0 阶段二路线与跟踪索引

从[阶段二总跟踪 #314](https://github.com/tangeai/xiaotai/issues/314)查看五条主线的依赖和进度，从[Milestone #2（3.0 阶段二）](https://github.com/tangeai/xiaotai/milestone/2)查找具体任务。负责人、状态和验收记录以各 Issue 为准。

## 阶段一验收基线

2026-12-25，[阶段一总跟踪 #176](https://github.com/tangeai/xiaotai/issues/176)与 [Milestone #1（3.0 阶段一）](https://github.com/tangeai/xiaotai/milestone/1) 验收关闭。
核心底座 P0 共 8/8 项（[#169](https://github.com/tangeai/xiaotai/issues/169)、[#170](https://github.com/tangeai/xiaotai/issues/170)、[#171](https://github.com/tangeai/xiaotai/issues/171)、[#172](https://github.com/tangeai/xiaotai/issues/172)、[#173](https://github.com/tangeai/xiaotai/issues/173)、[#174](https://github.com/tangeai/xiaotai/issues/174)、[#175](https://github.com/tangeai/xiaotai/issues/175) 和 [#152](https://github.com/tangeai/xiaotai/issues/152)）全部闭环，均已在实战派 ESP32-S3 上完成实板验证。架构边界例外从 238 条降至 117 条。

## 五大主线

按[协作规则第 7 节](../collaboration.md[#7](https://github.com/tangeai/xiaotai/issues/7)-优先级)，P0 优先处理安全、变砖、崩溃或阻塞发版的问题，P1 覆盖主要功能不可用、大范围影响或已承诺的路线图，P2 覆盖普通功能或单板问题。各主线列出优先级范围，具体定级见对应 Issue。

### 一、9 块存量开发板迁入共享工程（P0/P1）

按[迁移总清单 #154](https://github.com/tangeai/xiaotai/issues/154)迁移 BK7258 两块板（[#162](https://github.com/tangeai/xiaotai/issues/162)、[#163](https://github.com/tangeai/xiaotai/issues/163)）和 ESP-IDF 七块板（[#155](https://github.com/tangeai/xiaotai/issues/155)、[#156](https://github.com/tangeai/xiaotai/issues/156)、[#157](https://github.com/tangeai/xiaotai/issues/157)、[#158](https://github.com/tangeai/xiaotai/issues/158)、[#159](https://github.com/tangeai/xiaotai/issues/159)、[#160](https://github.com/tangeai/xiaotai/issues/160)、[#161](https://github.com/tangeai/xiaotai/issues/161)）。实战派 ESP32-S3 的板表能力前置任务见 [#305](https://github.com/tangeai/xiaotai/issues/305)。
迁移目标是清空 [tools/firmware_layout_allowlist.txt](../../tools/firmware_layout_allowlist.txt) 中的旧工程目录（9 → 0）。

### 二、共享交互与 4+1 显示解耦（P0/P1）

以[产品交互规范](../product/PRODUCT_INTERACTION_PROFILES.md)和[开发板能力声明与显示/交互对接指南](./board-capability-and-display-guide.md)为准。
设备端绑定确认默认关闭，保留可选开关（[#311](https://github.com/tangeai/xiaotai/issues/311)）。通过 Schema 和 ⑤ HAL 契约表达 4+1 显示能力（[#312](https://github.com/tangeai/xiaotai/issues/312)），在共享的 ① 界面与交互、② 业务层补齐手势和 AI 语音指令（[#313](https://github.com/tangeai/xiaotai/issues/313)）。

### 三、新芯片与新平台接入 3.0（P1/P2）

P1 覆盖独立 ESP32-C6（[#283](https://github.com/tangeai/xiaotai/issues/283)）、百里 ACE86S 的 JL701N/BR28（[#260](https://github.com/tangeai/xiaotai/issues/260)）和 RV1106（[#183](https://github.com/tangeai/xiaotai/issues/183)）。百里平台先确定契约（[#262](https://github.com/tangeai/xiaotai/issues/262)），再分项实现（[#263](https://github.com/tangeai/xiaotai/issues/263)、[#264](https://github.com/tangeai/xiaotai/issues/264)、[#265](https://github.com/tangeai/xiaotai/issues/265)、[#266](https://github.com/tangeai/xiaotai/issues/266)、[#267](https://github.com/tangeai/xiaotai/issues/267)、[#268](https://github.com/tangeai/xiaotai/issues/268)）。
P2 包括自组 ESP32-S3 Phone（[#244](https://github.com/tangeai/xiaotai/issues/244)）和远期的思澈 SF32LB52x（[#168](https://github.com/tangeai/xiaotai/issues/168)）。

### 四、清理架构债，边界例外归零（P1）

让桌面控制台与状态面板通过界面契约调用业务层（[#178](https://github.com/tangeai/xiaotai/issues/178)），解除业务层对 RTC 传输头文件的直接依赖（[#179](https://github.com/tangeai/xiaotai/issues/179)），将 Linux 和 Win32 桌面样例迁出 `firmware/`（[#180](https://github.com/tangeai/xiaotai/issues/180)）。以阶段一的 117 条边界例外为基线，逐项消除违规依赖。

### 五、遗留实板验收与文档维护（P1/P2）

P1 实板验收覆盖实时查看与设备设置页（[#137](https://github.com/tangeai/xiaotai/issues/137)）、ESP32-S31 Mosaico USB 控制台（[#138](https://github.com/tangeai/xiaotai/issues/138)）、P4 与 S3 双向通话和同房对讲（[#144](https://github.com/tangeai/xiaotai/issues/144)）、Xmini-C3 屏幕启动回归（[#282](https://github.com/tangeai/xiaotai/issues/282)）。实战派 ESP32-S3 迁移后，同步中英文指南（P2，[#35](https://github.com/tangeai/xiaotai/issues/35)）。

## 开工与合入

- **认领任务**。每个 Issue 只保留一个状态标签，从 `进行中`、`可开工`、`等待前置`、`待验收`、`仅跟踪` 中选择。认领前核对前置依赖与验收条件，具体实现挂在子任务下。
- **接口先行**。从最新 `3.0` 创建短期分支，向 `3.0` 提交单一主题的 PR。跨层接口先合入，再提交实现。受保护路径单独提 PR，由代码所有者批准。合入前同步最新基线并重跑[提交检查](../../AGENTS.md#提交前必须运行)。
- **平台可复现**。按[协作规则第 4 节](../collaboration.md[#4](https://github.com/tangeai/xiaotai/issues/4)-一个需求的完整流程)，在平台 README 分别列出工具链和 SDK 的官方下载链接、固定版本或提交哈希、SHA-256 和安装配置命令。禁止提交工具链、SDK 压缩包和编译生成的二进制产物。
- **验证有据可查**。按[验证状态](../../AGENTS.md#验证状态)记录“主机或 CI 已验证”“已编译”“已实板验证”或“待实板验证”，附命令或记录。只有在指定板卡上完成验收步骤并留下证据，才能标为“已实板验证”。
