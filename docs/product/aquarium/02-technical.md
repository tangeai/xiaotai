# 技术方案：一对一首版与后续应用边界

> **版本与范围说明**：第一期已落地一对一到访与本地模拟（详见[2.x 一对一首版实现](11-local-mvp.md)与[版本状态](12-current-status-and-rtc-apps.md)）；本文为架构与预算设计基线，其中多人扩展、通用应用装配目录与自定义图片包属于设计存档，未纳入当前可执行命令。

## 1. 已有基础与缺口

固定提交和逐项证据见[证据索引](05-evidence.md)。

| 能力 | 已有事实 | 本方案新增/待验证 |
|---|---|---|
| 跨平台分层 | product纯C状态/协议；platforms/common板级C契约；ESP-IDF/Beken适配；board.json；独立原生工程 | 扩展窄的RTC应用载荷、应用生命周期接口，不重造HAL |
| 产品运行时 | 单媒体所有者、generation、来电准入、联系人、room端口与租约 | 鱼缸作为房间上的应用；应用之间仍由产品仲裁，不能各自抢媒体 |
| 构建 | tools/build.py选择board+variant并转调原生工程 | 尚无通用社区app manifest/registry/--apps；新增选应用装配，保持旧构建默认不变 |
| 好友 | 服务端设备/用户申请、审批、删除；普通call检查accepted | group入房当前是房间号/密码，不验证与房主的好友关系；需邀请/批准适配 |
| 多人语音 | group assignment、connect-token、presence；WHIP到Room；0x2200 join；TiRTC混音 | 鱼缸用户“开关麦”替换PTT手势，仍只允许本地开麦；4台与回声表现待实测 |
| data | TiRtcSendCommand/on_command；TiRtcSendMessageStream/TIRTC_MEDIA_MESSAGE；P4已有send_stream_message | 这些只证明连接到对端的发送，不证明Room帮设备广播给其他成员；官方Room公开方法未提供自定义广播 |
| 传输语义 | 发送返回值/背压、连接错误、重连流程已有；SDK链接为预编译库 | 未找到应用data最大消息值、跨传输模式排序/可靠送达保证；不能把uint32长度当4GB可发送，也不能把send>0当送达 |
| 多路 | H5四查看者共享编码，只有最早者拥有talkback/command；普通CALL单活跃连接 | H5扇出不是会议混音；本地代码未见可直接拿来用的四独立远端语音混音器 |

## 2. 连接与控制面：双板 MVP 与多人扩展

第一期采用双板一对一 peer-call，复用已接受好友校验、音频呼叫与同连接命令/音频接口。控制消息在应用层补齐 ACK 与有界重试，不假设底层已有可靠有序保证。下方 Room 拓扑为多人扩展设计存档，非一对一首版前置依赖，详见[路线比较](10-route-options.md)。

```mermaid
flowchart LR
  A[房主设备\n鱼缸状态/模拟/素材] <-->|一条RTC：音频+应用data（广播待验证）| R[现有TiRTC Room\n混音+成员路由]
  B[访客B\n闭麦起始] <-->|一条RTC| R
  C[访客C…E] <-->|每台一条RTC| R
  X[现有xiaotai-server\n好友/批准/assignment/token/租约] --> A
  X --> B
  X --> C
```

这里的Room是传输/语音对端，不是新增鱼缸状态服务器；不保存鱼的位置、场景、图片或投喂历史。fish authority仍在房主。TiRTC已有基础设施参与信令和混音，网络也可能依赖ICE/STUN/TURN/中继；不能称为所有网络必然P2P直连，或无需服务器。[SDK链路模式证据 F6](05-evidence.md)

### 多人扩展前必须解决的两处真实缺口

**G1：同一Room连接上的应用data路由。** 首个探针在2/3台设备上发送带随机nonce的开发者范围命令/消息，验证Room是否有公开/供应方确认的广播/定向入口、成员来源标记、大小、速率、顺序/可靠性、是否回送自己。不要向0x2200塞未经支持的新method并当已实现；该通道是Room保留信令。仅SDK能发message不够。

若缺少路由，设计候选为在**现有RTC Room**加 `app-data` 有界转发：已完成join的连接可发，来源由已鉴权session注入，目标只能同房间，验证app namespace、包长/速率；状态仅复用房间成员与传输队列，无鱼缸内容数据库。必须单独核查TiRTC Room源码/供应方接口与修改权限；本次未获得该媒体服务实现，只读取官方公开契约和xiaotai-server。设计不会把“未找到”写成“底层绝对不支持”。若不能补该能力，多人Room的“单RTC连接同时语音+鱼缸广播”暂无法承诺；双板peer路线可独立验证。

**G2：好友申请进入多人房间。** 复用call_contact作为权限来源；新增窄的group邀请/批准入口（候选，不是已有API），身份来自现有JWT，房主批准绑定roomId、访问者deviceId、请求ID、TTL和assignment版本。多人适配一份申请一次批准，幂等且过期不能重放。不要复用一对一call房间当多人容器：它有唯一answered_by且其他被叫会收到accepted_by_other。现有group Change只核查设备归属、房号密码、配额，不等于好友权限。

服务端允许做的变化限于已有房间控制面：好友准入、邀请、每房容量/预占、离开。它们是现有服务扩展，并非新增鱼缸内容/模拟服务。若要求一行服务端代码也不动，则只能先用已有房号/密码手动加入验证，无法宣称“一键好友批准”已实现。

## 3. 容量、pending与离开

已确认多人产品上限`maxParticipants=4/maxVisitors=3`；双板peer-call本次会话限制`maxSessionParticipants=2/maxSessionVisitors=1`；服务端 group Room.Limit 已有，默认策略100且范围1–100，Limit在创建时记录。当前创建请求不带应用专属limit，**不能全局把所有多人对讲都改为4**；在现有create路径增加产品约束/受控purpose并由服务端固定4，是候选最小扩展。客户端不得自行传无限人数。

服务器已有Connect事务锁/leases计算，并先保存connecting预占，再调用外部token issuer，失败释放、返回前再次验代次。这个机制优先复用。申请批准阶段另需短TTL admission reservation，或把批准与现有connecting预占合并；并发最后一席必须在同一room锁/事务里统计 `active + pending`，同一device重连复用/替换其名额而非加一。预占建议10秒（与Room join时限协调），重连lease沿用服务端45秒/15秒心跳；明确过期清理与失败回收。不能仅端上判断人数后让所有人先接入。

固件中的连接配置也要分开理解：ESP starter把`TIRTC_OPT_MAX_CONNECTIONS`设为`XIAOTAI_H5_VIEWERS=4`，Beken app设置`max_connections=4`；这限制设备侧并发RTC连接预算，不限制一个Room连接内部的成员数。P4独立session路径的实际生效连接上限本次未从配置获得统一数值，不能补猜为4或5。本设计N=4时每端Room连接仍为1，额外H5/AI/CALL会话按媒体所有权策略拒绝/切换，不靠增大这个数字获得多人能力。

多人房主本地也维护最多3个pending与active visitor合计条目作为第二道保护；双板profile只允许1个，其余直接busy/ROOM_FULL。多人超过限制在group admission错误返回，或应用ROOM_FULL后受控leave/断开。已有call reject/hangup仅用于peer-call相应会话，不能任意拿其roomId去关闭group。官方Room已有room_full错误；多人房主结束时让所有访客离开并清理group assignment/lease，避免原intercom自动恢复重新入旧鱼缸。房主断线首期无选主：访客闭麦、结束、保留本地鱼；恢复由重新申请开始。

## 4. 应用宿主边界与构建命令

### 快速上手：现行可执行命令

当前仓库已实现的构建与本地模拟命令如下（实际板卡 ID 以 `python3 tools/build.py --list-boards` 为准）：

```sh
# 查看已登记开发板并校验清单
python3 tools/build.py --list-boards
python3 tools/build.py --validate

# 预演构建命令（示例：3.0 CoreS3-Lite 共享工程 / 2.x 立创 S3 独立工程）
python3 tools/build.py --board m5stack-cores3-lite --out output/m5 --dry-run
python3 tools/build.py --board lckfb-esp32s3 --variant default --dry-run

# 启动本地一对一鱼缸模拟器与可视化场景编辑页
python3 tools/aquarium.py simulate --port 8765
```

### 设计存档：未来通用应用装配与目录提案（未实现）

以下目录结构、SDK 生命周期抽象与 `--apps` / `--asset-pack` 构建参数仅作为未来多应用装配的设计存档，**当前版本尚未实现**（直接执行会报未知参数）：

```text
platforms/common/include/xiaotai_app_host.h      # 生命周期、事件、能力；纯C（设计存档）
platforms/common/include/xiaotai_rtc_data.h      # bounded send、peer identity、pressure（设计存档）
product/assembly/aquarium-peer.json              # app/feature/asset 选择（设计存档）
apps/aquarium/{app.json,include/,src/,tests/,assets/,README.md}
tools/apps/{validate,assemble,pack_assets}.py    # 开发期工具（尚未实现）
```

设计目标摘要：应用宿主仅暴露 `init / start / on_event / tick / render / suspend / stop` 窄接口与有界发送/存储/绘制能力，禁止应用直接调用网络、shell 或抢占 GPIO/TiRTC。编译期未选入应用时从构建图完全移除其源码、资源与任务。

设计存档参数示意（未实现，请勿直接执行）：`tools/build.py --board <board-id> --product <product-id> --apps aquarium --asset-pack org.xiaotai.basic@1.0.0`。

## 5. 语音：双板同连接与多人 Room 混音

双板一对一复用已有音频呼叫的音频流与同连接命令通道；必须在鱼缸 adapter 建立本地闭麦门控，避免沿用普通通话自动开放上行。现有接口提供可复用边界，实际并行语音/数据质量须按具体版本与目标板实测。以下 Room 混音分析仅适用于后续多人扩展设计存档。

已有 group 使用 WHIP 连接 TiRTC Room、音频流 1，由 Room 负责多人混音；设备接收单条协商后的下行混音，不要求本机为 3 位访客分别解码。房主仅负责鱼缸应用消息权限判断与广播，不转发音频。是否具备 mix-minus 及多端同时讲话回声表现须在三台以上实测核验。

当前 room `mic_state` 仅同步状态，不替代本地采集/发送门控。初次进入、重连、暂停与断开均先置 `uplink=false` 再更新 UI；仅本机操作可开启上行，远端命令不能打开本机麦克风。鱼缸构建不开启摄像头、不订阅视频，也不启动视频编解码任务。

S3/P4/Beken 的 AEC 须继续以真实扬声器最终 PCM 作为参考信号，不能以网络压缩包或未混音源替代。

### 为何不采用 P2P Mesh / Star（设计对比）

N 端 Mesh 需要 N(N-1)/2 条连接（4 台即 6 条，每端 3 路连接并各自解码混音）；Star 拓扑下访客互听需要房主转码混音，均会显著增加 MCU 负担与授权复杂度，因此不作为多人扩展推荐路线。

## 6. 带宽与调度预算（设计估算）

双板一对一按 600 B 状态包、5 Hz 及控制均摊 500 B/s 估算，单向应用载荷约 28 kbps（1.5 倍余量约 42 kbps）；G.711 A-law 8 kHz 单方向净载荷 64 kbps。下列四台并发与资源分发预算属于多人扩展与第二期图片包设计存档。

- **多人状态载荷（设计存档）**：房主单次发送、Room 扇出到 3 位访客时，访客合计下行约 84 kbps；如底层仅支持逐目标单播，房主上行同步放大，须在传输验证阶段核实。
- **音频载荷与协议开销**：G.711 A-law 8 kHz 单声道 20 ms 帧（160 B，50 包/s）净载荷 64 kbps；4 台全开麦时 Room 入口/出口各约 256 kbps，单台约 64 kbps 上行 + 64 kbps 下行（不含 RTP/DTLS/中继开销）。默认闭麦节省上行而不节省下行收听。
- **图片资源限流（第二期设计存档）**：每接收端上限 8 KiB/s、全房上限 24 KiB/s，拥塞时动态降速或暂停；256 KiB 素材包理想耗时约 32 秒/访客。
- **有界队列调度**：控制消息（16 槽 × 1 KiB）、游动状态仅保留最新（2 槽 × 1 KiB）、资源分块（4 槽 × 512 B）均与实时音频隔离，不在音频回调内解析应用数据；背压时优先降频游动与暂停资源分块以保护语音。

## 7. 内存预算：可计算，不冒充剩余RAM

MiB/KiB按1024计。以下为应用增量计划，不包括已存在SDK/Wi-Fi/TLS/LVGL/驱动/OS的全部用量，也不保证能塞入当前固件。

| 增量项目 | 最小档（A/基础包） | 推荐档（B） | 高配实验档（B） |
|---|---:|---:|---:|
| 目标屏/渲染 | 320×240 RGB565，15–20fps | 320×240 RGB565，20fps | 示例800×480 RGB565，20–30fps |
| 屏幕全帧单/双缓冲 | 150/300KiB（仅计算） | 同左 | 750/1500KiB |
| 可替代局部双draw buffer | 2×320×24×2=30KiB | 30–60KiB | 2×800×48×2=150KiB（不含必需scanout） |
| 解码后图集cache上限 | 32KiB | 256KiB | 1MiB |
| 图片工作集上限 | 8KiB逐行/块解码 | 32KiB；一图解码失败即占位 | 64KiB（必须匹配解码器实测） |
| 本地状态/场景/扩展 | 8KiB | 16KiB | 32KiB |
| 应用data队列/重组 | 12KiB | 24KiB | 48KiB |
| 音频PCM ring预算 | 16KiB | 16KiB | 32KiB |
| 应用增量合计（局部draw） | 约106KiB | 约374–404KiB | 约1450KiB |
| 闪存素材包/独立cache额度 | 内置≤64KiB；不接收自定义 | 活跃包≤256KiB，cache≤1MiB | 活跃包≤1MiB，cache≤4MiB |

合计未含应用线程栈、分配器、解码器库、AEC上下文和已有RTC堆；必须在map与实测报告单列，不能把预算当完整总和。PCM计算：16k×1ch×2B×20ms=640B/帧；上下行各100ms共6400B，16KiB是留余量的计划，不是当前代码真实分配。压缩缓存单列；AEC参考/算法缓冲另外测。单个64×64 RGB565+A8图像12KiB；128×128是48KiB；4帧图集192KiB。PNG压缩很小也可能展开占满内存。

P4的RGB/DSI显示可能必须有全帧scanout；不能用局部draw buffer公式直接删掉硬件framebuffer。800×480 RGB565双缓冲1.465MiB，加150KiB draw后，推荐高配总量要再加显示真实需求。ARGB8888同尺寸双缓冲2.93MiB。480×480 RGB565双缓冲900KiB。原产品已分配的缓冲可复用但不得重复算作空闲。

本地清单S3示例有8MiB PSRAM不等于剩余8MiB；ESP-IDF文档的32/64MiB映射上限也不是已焊接容量。S3 PSRAM的DMA描述符必须内部存储，flash/cache关闭约束和带宽竞争需保留内部DMA/连续堆。P4同样按能力分配器、实际PSRAM与显示驱动核实。未知M5不得套用CoreS3数据。[官方来源](06-research.md)

现有代码资源锚点：S3 starter主入口默认发送buffer256KiB、RTC线程最低24KiB；P4会话发送预算2MiB、worker32KiB/teardown8KiB、SDK锁等待500ms等是现代码，不是每连接固定成本。不能简单2MiB×4估算，也不能把这2MiB作为最大消息包。Beken外连最小heap门槛64KiB，表明连接资源需要实测。移植时逐阶段记录internal free/min/largest、DMA、PSRAM、task stack high-water、RTC send queue、CPU、flash实际增量。

## 8. 分阶段演进与验证门槛（设计存档）

1. **G0 只读设计**：输出协议、素材规范、示例与源码边界证据。
2. **G1 双板传输探针**：验证音频 peer-call 同连接命令/音频、来源、包长、顺序、丢包、闭麦、背压与重连，按[最小传输验证清单](08-transport-validation.md)留证；Room 数据广播单独作为多人扩展验证门槛。
3. **G2 两板一对一首版（仅内置包）**：实现纯 C 核心、宿主边界与内置基础包，复用 peer-call 音频与命令通道。
4. **G3 多人扩展（设计存档）**：在取得 Room 数据广播与好友准入证据后，按 4 台容量与满员拒绝场景验证。
5. **G4 自定义图片包与 RTC 分发（第二期设计存档）**：覆盖哈希缓存、分块限流、坏包拒绝与未选应用裁剪验证。
6. **G5 可选脚本运行时（设计存档）**：仅限受限沙箱与显式安装，需通过死循环、堆耗尽与阻塞调用对抗验证。

各阶段实施均遵循仓库红绿回归、对应目标板构建与独立实板验证口径；具体演进排期以 GitHub Issues / Milestones 为准。
