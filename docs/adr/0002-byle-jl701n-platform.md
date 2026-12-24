# ADR 0002：百里 JL701N / BR28 平台接入与 Build 31 能力迁移

- 状态：提议
- 日期：2026-12-24
- 取代：无
- 关联：[#260](https://github.com/tangeai/xiaotai/issues/260)、[#262](https://github.com/tangeai/xiaotai/issues/262)

## 背景

百里 ACE86S V3 使用 JL701N / BR28 主控和 BK7238 Wi-Fi 模组，是一款无屏、单按键语音终端。
独立分支 `feat/byle-jl701n-release` 的 Build 31 已具备 BLE 配网、绑定、唤醒、AI 对话、微信通话及异常恢复能力。
[Build 31 提交记录](https://github.com/tangeai/xiaotai/commit/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5)记录了 AI 对话、微信 5 分 40 秒单讲与双讲、切回 AI 的实板回归。

现有[编译清单](https://github.com/tangeai/xiaotai/blob/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5/firmware/byle/br28/ace86s-xiaotai/app/filelist.inc)将应用状态机、云端协议、媒体处理和硬件适配集中在百里工程中。整体合入会让两套业务实现长期并存，主线修复也难以同步。
本次以 Build 31 为产品行为和稳定性基线，以 [3.0 快照 65d12985](https://github.com/tangeai/xiaotai/commit/65d129854f893bc784fe51f0f8f234e5ac1dc1e6) 为架构对照，按 PRD v2.1 的七层职责逐步迁移。

## 决定

### 1. 复用主线业务，按层迁移平台差异

各阶段从最新 `3.0` 创建短分支，保留 Build 31 供回归对照。复用 #257、#259、#261、#270 已有微信接口、会话逻辑及修复，不整体合并历史分支。

| 层级 | 职责与边界 |
|---|---|
| ① 交互 | 无屏单键与唤醒转换为已注册动作，不持有通话会话 |
| ② 业务 | 复用 AI、联系人及微信状态机，决定是否切换及何时超时 |
| ③ 公共基础 | 统一管理五类资源的冲突、撤销和异步归还 |
| ④a 云与传输 | 复用云端协议、信令和 RTC 后端，隔离 TiRTC 私有接口 |
| ④b 媒体 | 负责方向化音频格式、编解码、缓冲、混音与媒体生命周期 |
| ⑤ HAL | 提供逻辑按键、PCM、AEC 及能力查询 |
| ⑥ 驱动 | 复用已有外设驱动，集成音频通过统一 HAL 暴露 |
| ⑦ 平台 | 封装 RTOS、存储、BLE、Wi-Fi UART、ADC/DAC、唤醒及物理资源管理 |

本期不接入屏幕、摄像头、视频、设备间通话或多人对讲。

### 2. 采用单一共享工程和板表

仅登记 `firmware/byle/app/` 为百里共享工程根，负责启动、板表挂载及构建配置。
芯片适配归入 `port/byle/`，原厂类型不进入公共头。
将[现有板表](https://github.com/tangeai/xiaotai/blob/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5/boards/byle/ace86s-baseboard-v3/board.json)升级至统一 Schema，在 `boards/byle/ace86s-baseboard-v3/board.json` 声明实际硬件和可选能力。
布局与板表校验保持现有 ESP、Beken 兼容，不新增布局或依赖边界豁免。

以 SDK `e7d78bb0431444f1da1151e53ecac5590b4d6460` 和 `pi32v2-r3` 工具链为起点。逐项评估原有 9 份补丁，记录必要修改、验证方法和退出条件。移除前须验证替代路径。

### 3. 将 TiRTC 开发验证与正式发布分开

JL701N 适配已有可用的 Nano 2.7.0 mini 测试制品。现有来源校验要求 `idf_versions`，不能准确描述该平台。
在 A2 单独评审 `net/rtc/sources.json` 和校验工具的非 ESP 来源格式，保持 ESP-IDF 原有校验行为。

开发期仅使用经审批登记的测试来源，固定芯片、工具链、接口版本、完整来源 commit、下载地址和原包、静态库、平台头文件的 SHA-256。缺项或摘要不符时拒绝使用。测试来源与正式来源明确区分，`libTiRTC.a` 不入库。

通过 `net/rtc/tirtc/` 接入统一后端。最终集成时切换至官方正式制品，更新来源及摘要，复核接口与二进制兼容性，并重新构建、执行实板回归后交付。

### 4. 补齐音频格式和可取消来电混音

[Build 31 AI 链路](https://github.com/tangeai/xiaotai/blob/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5/platforms/byle/runtime/src/xiaotai_tirtc.c#L2080-L2082)采用 16 kHz A-law 上行、16 kHz Opus 下行，帧长 20 ms。公共媒体和 RTC 契约按方向声明格式，保留原有 8 kHz PCMA 默认行为。

现有[提示音入口](https://github.com/tangeai/xiaotai/blob/65d129854f893bc784fe51f0f8f234e5ac1dc1e6/core/media/src/pipeline.c#L322-L327)拒绝活动会话期间播放。新增按来电代次启停的混音能力，使铃声与 AI 下行共存。取消、超时或拒接只清理对应来电，过期事件不得中断新会话。

### 5. 以实际资源归还作为会话切换条件

[现有框架](https://github.com/tangeai/xiaotai/blob/65d129854f893bc784fe51f0f8f234e5ac1dc1e6/common/framework/src/framework.c#L1313-L1341)在撤销旧活动后即可登记新活动。百里还需等待 RTC 退出、音频停止、ADC 归还及物理内存满足准入要求。

同一时间只允许一个前台媒体会话。来电通知不取得通话资源。② 发起切换并管理代次及截止时间，③ 按资源冲突撤销旧租约、等待归还确认，⑦ 经统一接口报告实际就绪状态。全部就绪后才能启动新会话。超时进入清理恢复流程，避免带着未释放的资源强行启动。

保留 Wi-Fi UART 发送错峰、RTC 线程唤醒、物理内存准入、线程栈恢复、DAC 回声参考及 KWS 与 ADC 交接机制。具体硬件阈值由平台管理，不在板端另建业务仲裁器。

### 6. 保持无屏单键产品行为

- 空闲时单击或语音唤醒进入 AI，双击呼叫首位微信联系人。AI 中单击结束对话，双击先确认联系人有效，无联系人时保留 AI。
- AI 中来电混音播铃。单击接听时先完成资源交接，双击拒接、对方取消或等待 45 秒超时均保留有效 AI。已有待接来电或通话时，后续来电按忙线处理。
- 外呼等待时单击取消，通话中单击挂断、双击忽略。通话结束返回空闲，允许再次唤醒，不自动恢复上一轮 AI。
- 保留绑定身份及 Wi-Fi 持久化、断电恢复、断网重连和异常清理行为。验收细节见 #260。

## 后果

本 ADR 仅提出架构决策。获批合入后，A1 分别处理布局和板表，A2 处理制品来源及校验，A3 由各公共模块按职责提交增量契约和兼容性测试。受保护路径由代码所有者审批，接口先于实现。

B 阶段提前验证最小共享工程的构建、实板启动及内存和线程栈预算。C–F 逐层集成并记录资源增量。G 阶段切换正式制品，完成离线打包及八组整机回归。

**尚待验证**：3.0 在 JL701N 上的资源余量、补丁最终保留范围、KWS 授权与恢复、音频质量和来电混音、反复切换稳定性及正式制品兼容性。主机检查、目标编译和实板结果分别记录，Build 31 的验证记录不计入 3.0 验收。

## 参考

- [PRD v2.1](../framework/architecture/prd-framework-architecture.md)
- [新芯片接入指南](../../skills/port-new-chip/SKILL.md)
- [迁移规划与补丁评估](https://github.com/tangeai/xiaotai/issues/260#issuecomment-7997225618)
- [A–G 子单及依赖表](https://github.com/tangeai/xiaotai/issues/260#issuecomment-7999151157)
