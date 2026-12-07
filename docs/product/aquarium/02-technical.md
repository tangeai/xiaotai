# 技术方案：一对一首版与后续应用边界

> 当前首版已经转为仅本地开发的一对一访问；以下保留长期设计与历史调查基线。实际已实现范围、运行命令、协议差异及未验证项以 [当前首版](11-local-mvp.md) 为准；多人/图片包不在本轮实现，未提交或部署。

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

## 2. 连接与控制面：双板MVP与多人扩展

本轮确定只做一对一；先双板peer-call验证，复用accepted好友检查、audio call和同connection命令/音频接口。控制消息补应用ACK和有界重试，不假称底层已有可靠有序保证。下面Room图是多人扩展目标，非首步MVP强制依赖；见[路线比较](10-route-options.md)。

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

## 4. 最小可迁移应用SDK与目录

```text
platforms/common/include/xiaotai_app_host.h      # 生命周期、事件、能力；纯C
platforms/common/include/xiaotai_rtc_data.h      # bounded send、peer identity、pressure
platforms/<sdk>/.../app_host_adapter.*          # 调度/存储/绘制/RTC适配
product/src/xiaotai_runtime.c                  # 保留媒体所有权与产品仲裁
product/assembly/default.json                  # 原产品默认装配（候选）
product/assembly/aquarium-peer.json           # app/feature/asset选择
apps/catalog.json                              # 社区条目索引/兼容性，不是运行时下载商店
apps/aquarium/{app.json,include/,src/,tests/,assets/,README.md}
apps/door_access/{app.json,...}                 # 独立协议与权限
apps/game_example/{app.json,...}                # 独立领域消息
sdk/examples/hello_room/                        # 无鱼缸依赖的最小示例
tools/apps/{validate,assemble,pack_assets}.py    # 开发期工具；尚未存在
boards/<vendor>/<board>/board.json              # 保持板型事实与构建入口
firmware/<sdk>/<target>/<project>/               # 保留原生SDK工程
```

SDK只设 `init(host,caps) / start(session) / on_event(typed_event) / tick(dt) / render(view) / suspend(reason) / stop()`；init后不自动开网络服务。host提供有界 `send(control/latest/bulk)`, capability查询、本地存储小对象、静态资源句柄、输入意图与绘制接口。应用不能调用任意shell/网络、改GPIO所有权或自行启动TiRTC。生命周期包含会话generation、取消、队列释放和渲染对象销毁。只一个前景应用即可，先不要复杂后台app图/依赖注入框架。

能力声明分开：平台提供RTC/任务/存储，板卡提供screen尺寸、颜色、audio-in/out/AEC、实际资源预算，应用声明`required`与`optional`。鱼缸必需display+rtc-session-app-data；peer_call_adapter和room_adapter实现同一应用host端口，语音可选audio-in/out；缺麦只收听，无AEC的板型不得默认全双工外放，可禁开麦/要求经验证的耳机模式。声明可编译不等于实板证明。

编译选择必须生成源码列表、依赖列表、资源列表与启动注册表；没有选择aquarium时不编译其C文件、不链接图集、不创建其任务/缓存、不开其网络入口。`--gc-sections`不能替代从构建图移除依赖，静态初始化/whole-archive仍可能保留。分离`ROOM_TRANSPORT`与原对讲UI，让鱼缸复用语音无需同时带上不需要的界面；原产品选项默认维持现状。

**当前已有命令**：`python3 tools/build.py --board 'lckfb-esp32s3' --variant 'default' --dry-run`。**未来候选命令**（现版本执行会报未知参数，报告未执行）：

```sh
python3 tools/build.py --board 'lckfb-esp32s3' --variant 'default' --product 'aquarium-peer' --apps 'aquarium' --asset-pack 'org.xiaotai.basic@1.0.0'
python3 tools/build.py --board 'waveshare-esp32p4-touch-lcd-43c-v10' --variant 'default' --product 'aquarium-peer' --apps 'aquarium'
python3 tools/build.py --board '<确认后的M5板ID>' --variant 'default' --product 'default' --apps 'door_access'
```

产品profile固定voice开关、无视频，不要求普通用户手填协议参数。具体board ID必须来自当时`--list-boards`，第三条是占位，不能当现成可用板。

## 5. 语音：双板同连接与多人Room混音

双板MVP复用已有audio call的音频流与同connection命令通道；必须在鱼缸adapter建立本地闭麦门控，避免沿用原通话自动开放上行。现有接口证明有可复用接缝，未证明鱼缸语音/data并行、可靠性或声音质量已验证。以下Room混音讨论针对多人扩展。

已有group使用WHIP连接TiRTC Room、音频流1，Room负责多人混音；设备接收一条协商后的下行混音，不要求本机为3访客解码3路。源码中本地单OpusDecoder及铃声混入不能证明存在多远端混音器。房主只做鱼缸应用消息权限判断/广播，不转发音频；音频由现有Room。是否mix-minus排除自己的声音及所有成员互听，需3台同说实测/服务契约确认，不能只从“混音”推导零回声。

当前room mic_state只同步状态，不替代本地采集/发送门控。初次进入、重连、暂停、断开都先`uplink=false`，再显示UI；仅本机手势事件可开，远端命令不能触发。停止上行不必停扬声器，不挂断RTC；如果唤醒等仍使用麦克风硬件，也必须明确没有向房间发送。鱼缸构建不启摄像头、不订阅视频、不启动视频编解码任务。

已有S3/P4/Beken的AEC需继续使用真实扬声器最终PCM作参考；不要把网络压缩包/原始未混音源当参考。硬件AEC配置与4台同时讲话回声质量是两类证据；后者未验证。

### 为什么不默认P2P mesh/star

N端mesh需要N(N−1)/2连接：本设计4台6条，每端3连接；每端收3路独立语音，需要按发送者独立jitter/解码并本地混音。star只有N−1条板间连接，但若访客只连房主，访客不会自动听见其他访客；房主必须转发压缩音频或解码混音+每目标mix-minus再编码。两者均改变原“每台一条Room连接”目标、增加MCU资源和授权问题，故仅作为架构比较，不作为当前推荐落地路线。

## 6. 带宽与调度预算（设计估算）

双板MVP若同样保守按600B状态包、5Hz及控制均摊500B/s计，房主到唯一访客28kbps，1.5倍余量约42kbps；双向控制另按实际请求率计。G711A 8k每端单方向64kbps载荷，双板全部开麦是两路上行/两路下行各合计128kbps。下述四台、资源分发预算分别属于多人扩展与第二期，不是首步MVP资源承诺。

鱼缸状态包假设UTF-8 JSON `S=600 bytes`（含最多4条鱼与信封，保守保留600B包预算，实际以编码器测量为准），`f=5Hz`，控制/快照均摊`C=500B/s`；单接收端 `(Sf+C)*8=28kbps`应用载荷。房主发一次、Room扇出到N−1：房主上行约28kbps，总4台时其余3台访客下行合计84kbps；若API只支持逐目标发，房主上行也乘N−1，必须先核查。按1.5倍作初始链路余量：每接收端约42kbps，不含音频/ICE/TURN/极端重传。状态若超过600B，按实际字节重算。

当前共享room合同与join可见G711A 8k/mono（具体端应以协商回显为准）：若采用官方推荐20ms，则160B一帧、50包/s=64kbps单方向音频载荷。注意共享`xiaotai_media_contract.c`的ROOM条目写`frame_samples=320`，按8k计算为40ms，与20ms不能直接等同；本次未跑采集链路，实际包周期必须抓包核对。4台全开麦时Room入口4×64=256kbps、出口4×64=256kbps；每台约64上+64下，而非3倍下行。16k G711A则各128kbps；

Opus 16–24kbps是可评估协商档位，不保证当前固件/Room组合已验证。协议开销每包假设60B且20ms时额外24kbps/方向（40ms则12kbps），实际含TRP/DTLS/中继须抓包。默认闭麦只省上行，不省下行收听。

推荐级资源传输每接收者8KiB/s上限、全房24KiB/s上限（3访客×8KiB/s），按拥塞动态减半/暂停；256KiB包理想32秒/访客，全房3访客总768KiB在总上限下也至少32秒，重传/语音抢占后更久。不能承诺“立刻同步所有图片”。广播时已经缓存者丢弃无用块；定向missing-range更省。

调度：小型入房/关麦/ACK/leave等控制有独立有界队列；音频使用既有实时队列优先调度；游动只保留最新包；bulk最低。控制不能无限挤压音频；发送token bucket和每轮字节限额区分业务优先与SDK是否可保证传输QoS。建议控制16槽×1KiB、游动2槽×1KiB、bulk窗口4×512B，单次解析不在音频回调执行。背压时丢旧游动、5→2Hz、停bulk，控制超时重试有界；数据与语音仍共享网络/CPU，不能声称互不影响。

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

## 8. 分阶段改动与验证门槛

1. **G0只读设计（本次）**：文档/示例/证据；完成。未执行代码或硬件测试。
2. **G1双板传输探针**：先验证audio peer-call同连接命令/音频、来源、包长/顺序/丢包、闭麦、背压与重连；按[最小传输验证清单](08-transport-validation.md)留证。Room广播另为多人扩展门槛，不阻塞独立双板验证；两条路线都未运行实测。
3. **第一期G2两板MVP（仅内置包）**：只增加aquarium纯C核心、最小host边界、内置包；复用peer-call控制面/音频与通用应用host端口；HELLO/snapshot/feed；闭麦一键开关；无视频。变更集中在product runtime准入、两个平台adapter与装配，不迁整个UI架构。
4. **多人扩展G3（不强制MVP首步）**：先验证Room数据广播/来源契约和好友准入/容量适配，再三台交叉互听、加入第四台；另用第5台验证满员拒绝；多人同时开麦、最后一席竞争、弱网、房主掉线、迟到回调、重连、跨版本；连续2小时、进出100轮，含S3/P4混合。以每台到Room1条连接测量，避免误按板间3连接。
5. **第二期G4图片包与RTC分发**：hash缓存、分块、坏包、额度、传输中喂食/语音；先小图/图集后大背景；预转码与社区贡献CI。未入选应用的代码/依赖/资源/启动项裁剪检查。
6. **后期G5可选脚本研究**：单独profile与显式安装，先恶意死循环/堆耗尽/原生调用阻塞验证，不进入默认MVP。

每个实施阶段遵守仓库AGENTS和tests/README的红绿回归与相关板构建；模型/静态测试不能替代真实音频、显存、PSRAM/DMA和弱网验收。本次文档的JSON、内部hash、容量和阶段一致性检查与项目主机检查分别记录在交付校验报告及PR；未构建固件或运行真实传输/实板测试。完整JSON Schema验证是否执行必须按实际本地依赖状态报告。
