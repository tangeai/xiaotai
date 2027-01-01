# 小钛架构与二次开发

[快速体验](README.md) · [架构与二次开发](ARCHITECTURE.md) · [参与开发](CONTRIBUTING.md) · [完整文档](docs/README.md)

[中文](ARCHITECTURE.md) · [English](ARCHITECTURE.en.md)

在小钛 3.0 上，调长来电响铃时间、换一颗麦克风芯片、修复通话单向无声，各有不同的入口。前两项从产品清单和板卡清单查起。第三项要沿着会话、传输和媒体管线追踪同一帧声音。

## 产品能力

小钛是框架的默认参考产品。它要求 AI（人工智能）对话和设备呼叫，可选微信通话、多人对讲、H5（网页端）实时查看与对讲、视频通话。最终可用范围取决于产品选择、板卡能力和构建配置。

| 要回答的问题 | 从哪里查 | 例子 |
|---|---|---|
| 产品允许什么行为？ | [小钛产品清单](products/companion/product.json) | 手动接听，响铃 30 秒，视频能力不匹配时回退语音 |
| 板上装了什么？ | [CoreS3-Lite 板卡清单](boards/m5stack/cores3-lite/board.json) | 屏幕、触摸、音频器件和总线 |
| 输入如何变成操作？ | [联系人界面](app/companion_ui/src/companion_contacts.c) | 首页电话按联系人数量分流到授权、详情或通讯录，实体快捷键优先呼叫首位微信联系人 |

[门铃](products/doorbell/product.json)、[看护](products/elderly-care/product.json)和[无屏语音产品](products/voice-companion/product.json)使用同一套契约。以无屏产品为例，`voice-companion` 是产品，`headless-key` 是交互档位，`headless_key` 是应用。

## 分层方式

设计目标是用 `product.json` 选产品策略，用 `board.json` 换已支持的外设，把芯片移植隔离在底层，并允许单独交付界面包 `ui.bin`。新器件仍需驱动。能否独立更新界面，要看目标构建的加载与校验能力。

图中实线表示主要调用入口，虚线表示事件或数据流。第 ③ 层只管资源，④a 和 ④b 各自独立。完整依赖以[架构产品需求文档 v2.1](docs/framework/architecture/prd-framework-architecture.md) 第 1.4、5、6 节为准。

```mermaid
flowchart TB
    UI["① 界面与交互"] -->|注册动作| B["② 业务状态机"]
    B -.->|事件与只读快照| UI
    B -->|申请与归还| R["③ 资源仲裁"]
    B -->|云服务接口| N["④a 云服务与传输"]
    B -->|媒体控制口| M["④b 媒体管线"]
    N -.->|下行帧| M
    M -.->|上行帧| N
    M --> H["⑤ 外设抽象"]
    H --> D["⑥ 器件驱动"]
    H -->|集成外设| P["⑦ 统一芯片接口与原厂工程"]
    D -->|总线| P
    N -->|网络| P
```

### 目录导览

| 模块 | 当前入口 | 职责与边界 |
|---|---|---|
| ① 界面与交互 | [app/](app/) · [界面契约](common/framework/include/xiaotai/ui_contract.h) | `ui_core`、`companion_ui`、主题、`status_panel`、`headless_key`、`lua_ui` 和 `desk_console` 使用动作与快照。界面和 Lua 不直接操作网络、文件或外设 |
| ② 业务 | [core/live/](core/live/) · [cloud/](core/cloud/) · [identity/](core/identity/) | 纯 C 状态机管理会话、绑定和身份。协议字段留给 ④a。[desk](core/desk/CMakeLists.txt) 仍接入实时业务和桌面样例 |
| ③ 会话与资源仲裁 | [common/framework/](common/framework/) · [租约使用方](core/live/src/session_lease.c) | 麦克风、扬声器、摄像头、屏幕、链路分别授权。业务决定何时接听 |
| ④a 云服务与传输 | [net/api/](net/api/) · [net/rtc/](net/rtc/) · [net/src/](net/src/) | 云协议、信令与传输。只有 [TiRTC 适配目录](net/rtc/tirtc/) 可调用 TiRTC 软件开发工具包（SDK） |
| ④b 独立媒体管线 | [core/media/](core/media/) · [分析插件](core/media_plugins/) | 暂存于 `core/`，按 ④b 约束。处理编解码、回声消除、抖动缓冲、同步、录音和提示音 |
| ⑤ 外设抽象 | [boards/](boards/) · [hal/include/](hal/include/) · [hal/src/](hal/src/) | 提供逻辑外设和能力表，公开头不暴露原厂类型 |
| ⑥ 跨芯片外设驱动 | [hal/drivers/](hal/drivers/) | 按型号注册控制面驱动，只用统一总线、系统与延时接口和公共日志 |
| ⑦ 芯片接口与工程 | [port/](port/) · [firmware/](firmware/) | 按能力实现可选接口。原厂工程保留最小启动、生成板表挂载和工程配置 |

[公共基础](common/)提供事件总线、日志、存储等机制。[装配入口](assembly/live_start.c)连接各模块。ESP-IDF、Beken、Linux 分别使用 `firmware/esp-idf/app/`、`firmware/beken/app/`、`firmware/linux/app/`，不在工程内复制产品策略。

维护 2.x 时看[旧产品运行时](product/README.md)、[旧平台接口](platforms/common/README.md)和[旧 S3 工程](firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/ARCHITECTURE.md)。3.0 仍使用部分[共享资源](product/assets/)和平台依赖，迁移前先查构建引用。

## 会话与媒体生命周期

一条音频链路至少要核对三件事。业务是否允许进入，所需资源是否已授予，这个方向的媒体流是否就绪。下图以联网会话为例，本地录音和提示音无需先建立网络连接。

```mermaid
sequenceDiagram
    participant B as ② 业务
    participant R as ③ 仲裁
    participant N as ④a 传输
    participant M as ④b 媒体
    B->>R: 请求本次会话所需资源
    opt 有冲突且允许抢占
        R->>R: 通知原持有方收尾，等待归还
    end
    R-->>B: 授予租约
    B->>N: 建立连接
    N-->>B: 已连接
    B->>M: 准备本地方向
    N-->>B: 按业务确认接通与订阅
    B->>M: 开放已就绪方向
    M-->>N: 上行帧
    N-->>M: 下行帧
    B->>M: 停止上行，按退出原因处理尾音
    B->>N: 断开并等待回收
    B->>R: 归还本次租约
```

租约未授予时，按策略等待或拒绝。连接成功后仍要逐向核对订阅和首帧。失败或取消时清理已取得的资源。回调和归还操作都核对代次，防止旧连接释放新会话的资源。

## 业务进入与会话优先级

小钛默认把来电通知和媒体所有权分开。设备呼叫或微信来电先登记为待接听，提示用户，**不立即停止当前业务**。AI 对话、H5 和多人对讲的媒体切换要等用户接听。

```mermaid
flowchart TB
    A["收到来电"] --> Q{"已有待接听或一对一通话？"}
    Q -->|是| Busy["返回忙线"]
    Q -->|否| Ring["登记待接听，当前业务继续"]
    Ring --> Act{"用户操作"}
    Act -->|拒接或超时| Clear["清除提示，保留原会话"]
    Act -->|接听| Stop["停止冲突媒体，等待释放"]
    Stop --> Room{"原来在多人对讲？"}
    Room -->|是| Keep["保留房间分配"]
    Room -->|否| Call["取得资源后进入通话"]
    Keep --> Call
    Call --> EndCall["挂断后默认不自动回房"]
```

房间分配记录用户属于哪个房间，媒体连接表示此刻能否收发声音。接听时断开房间媒体并通知离线，保留平台分配。恢复策略见 `resume_room_after_call`。检查冲突时对照[状态优先级](docs/product/PRODUCT_REQUIREMENTS.md#5-状态优先级)和[房间实现](core/intercom/src/live_session_room.c)。

## 音视频合同

从设备看，上行是发往远端，下行是从远端接收。先按业务和方向查逻辑流编号，再查双方协商的编码。

| 业务 | 上行 | 下行 |
|---|---|---|
| H5 实时查看与对讲 | 音频 10、视频 11 | 音频 14 |
| 设备呼叫 | 音频 10、视频 11 | 音频 10、视频 11 |
| 微信通话 | 音频 0、视频 1 | 音频 0、视频 1 |
| AI 对话、多人对讲 | 各自使用音频 1 | 各自使用音频 1 |

例如，网页能听到设备，设备却听不到网页时，先查本地播放是否就绪、设备是否成功订阅 14 号流。网页订阅 10 号流只打通设备上行。

3.0 微控制器共享工程默认采用单声道 G.711 A-law，8 kHz、20 ms 对应 160 字节。Linux 开启 `XIAOTAI_LIVE_PACKET_AUDIO` 时，AI 双向使用 Opus 16 kHz，房间上行 A-law 8 kHz、下行 Opus 16 kHz。按[媒体合同](docs/product/MEDIA_CONTRACT.md)核对构建宏、能力上报和实际帧。

## AEC 回声消除

声学回声消除（AEC）把扬声器实际播放的脉冲编码调制（PCM）采样作为参考，从麦克风信号中消除回声，再编码上行。即使采集用 16 kHz，网络也可以用 8 kHz。

若远端听到自己的声音，先核对两路采样率、声道和帧长，再检查播放队列延迟、参考不足与积压计数。用同板同固件分别测试单讲和双讲，确认消除回声时仍能听清近端说话。

## 板卡、变体与证据

一次构建只选一个板卡 ID 和一个变体，产品另选。立创实战派 ESP32-S3 同一实物有两个工程入口。3.0 用 [lckfb-szpi-esp32s3](docs/boards/lckfb-szpi-esp32s3/README.md)，2.x 用 [lckfb-esp32s3](docs/boards/lckfb-esp32s3/README.md)。先核对工程和分区，再选包。

- `board.json` 说明构建选项。`peripherals` 中 `required`、`optional`、`absent` 表示预期装配、可选、缺席。未填时不能推定存在。
- [Hardware IR（硬件信息记录）](boards/m5stack/cores3-lite/hardware-ir.json)或探测报告记录器件、接线、来源和证据等级。
- 实板记录绑定板卡版次、变体、源码提交、固件版本、SHA-256 校验值、步骤与结果。不同固件或变体分别验收。

## 二次开发路径

| 任务 | 第一步 | 验收重点 |
|---|---|---|
| 修改响铃时间 | 查 `products/<id>/product.json` 的 `ring_timeout_s` 和[消费代码](core/live/src/live_business.c) | 超时清除待接听，其他产品策略不变 |
| 增加页面 | 查界面契约及 [Lua 接口](app/lua_ui/API.md) | 已注册动作可达，缺少硬件时可降级 |
| 更换音频器件 | 对照[已有驱动](hal/drivers/es7210/README.md)和[新增开发板流程](CONTRIBUTING.md#新增开发板) | 总线、供电、采集与回放 |
| 移植芯片 | 先读[新增芯片平台流程](CONTRIBUTING.md#新增芯片平台) | 最小启动、可选能力、首板完整构建与实测 |

## 验证方式

在仓库根目录先检查板表和模块边界，再运行主机测试。下面的预演命令只显示构建选择，若提示缺少 TiRTC SDK，先按板卡指南补齐依赖。核对目标后去掉 `--dry-run` 才会编译。

```bash
python3 tools/build.py --validate
python3 tools/check_3_0_boundaries.py
python3 tools/run_3_0_host_tests.py
python3 tools/build.py --board lckfb-szpi-esp32s3 --dry-run
```

主机检查、目标编译、硬件在环测试（HIL）各自记录。按[测试说明](tests/README.md)在目标板验证启动、外设和受影响的业务，保留失败时的日志与恢复步骤。

## 继续阅读

[参与开发](CONTRIBUTING.md) · [开发板目录](docs/boards/README.md) · [架构决策](docs/adr/README.md) · [推荐指南](docs/skills/Skill清单与推荐指南总览.md) · [术语表](docs/glossary.md)
