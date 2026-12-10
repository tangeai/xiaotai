# 通用应用信封与 aquarium v1（新增设计，尚无实现）

> 当前首版已经转为仅本地开发的一对一访问；以下保留长期设计与历史调查基线。实际已实现范围、运行命令、协议差异及未验证项以 [当前首版](11-local-mvp.md) 为准；多人/图片包不在本轮实现，未提交或部署。

现行多人产品上限固定`maxParticipants=4/maxVisitors=3`；双板MVP协商`transportProfile=peer-call/maxSessionParticipants=2/maxSessionVisitors=1`，Room路线最多4/3。每设备一条基础鱼，产品最多4条；首期只用内置基础包，ASSET_*图片传输为第二期可选能力。

本协议定义传输中立的应用层语义：双板peer-call与多人Room由不同adapter承载；不宣称现有Room服务已接受这些method。各自底层绑定必须先通过[验证清单](08-transport-validation.md)；不要复用Room保留0x2200的信令命名空间。TiRTC开发者命令范围、stream ID冲突及媒体ID遵从各目标SDK头文件；具体APP_DATA命令/流号由集中注册表分配，不能在产品设置界面暴露。

## 1. 通用核心只管路由/协商

信封字段：`envelopeVersion=1, appId, protocolVersion, type, sessionId, epoch, from, messageId, seq, payload`。`to`可为host/某participant/room。`from`必须由已接受peer-call的对端身份/connection映射，或Room转发层可信成员元数据校验，不能只相信JSON自报。`sessionId`是本次鱼缸访问随机ID，与Room room_id分开；`epoch`是房主本次启动nonce。

`messageId`为sender boot nonce+单调计数或UUID，`seq`每发送者本次session递增；时间戳不作为身份或权限依据。

HELLO在peer-call传输连接且业务接受就绪之后，或Room join成功之后发送；Room路线必须先完成Room自身join协议，应用消息等待HELLO_ACCEPT。HELLO含支持的信封/领域版本区间、`requiredCapabilities/optionalCapabilities`、接收最大包、图像格式、活跃包/缓存预算、是否支持语音收听/麦克风、扩展命名空间版本、已缓存资源hash摘要/清单请求。HELLO_ACCEPT由房主选择交集、确认房主ID、容量/角色、逻辑坐标版本、状态频率和协议上限。

无交集或缺必需能力返回`UNSUPPORTED_VERSION/CAPABILITY_REQUIRED`再退出；未知optional能力忽略。

首次sessionId可由已批准邀请携带；尚不知道房主epoch时HELLO允许`epoch=null`，只用于协商，HELLO_ACCEPT后所有消息必须匹配房主固定epoch。seq/eventCounter限定为JSON可精确表示的无符号32位整数，不作无限浮点计数，接近溢出时重新建立应用session；重连generation与持久fishId分开。

ACK、ERROR、PING/PONG、ASSET_*是通用基础，不放投喂/鱼所有权。门禁使用自己appId与access协议、独立强鉴权和本地确认，不能把aquarium.FEED改名后当开门；游戏也拥有自己的域协议与可信规则。

## 2. Aquarium领域

| 消息 | 发送权限 | 语义 |
|---|---|---|
| JOIN_REQUEST/JOIN_ACCEPT/ROOM_FULL | 访客申请/房主审批，须关联控制面准入 | 场景同步前建立访问角色；应用准入不能取代服务端令牌前的容量预占 |
| SCENE_SNAPSHOT | 房主 | 完整revision、scene、鱼列表、包hash、simulationTick、最近事件水位 |
| SCENE_DELTA | 房主 | `baseRevision`→`revision=base+1`；有界set/remove操作；内容/外观等离散变化 |
| MOTION_STATE | 房主 | 每鱼位置/速度/目标、tick、motionSeq；可丢旧帧、不做可靠重传 |
| FEED_REQUEST | 成员 | 意图：eventId、位置、foodKind；不允许直接改饥饿值/状态revision |
| FEED_APPLIED | 房主 | 校验/限流后提交一次，携带eventId、revision、结果；可重复回同一结果 |
| RESYNC_REQUEST | 成员 | revision缺口、epoch变化、重连或checksum错误请求快照 |
| MEMBER_LEAVE/FISH_REMOVE/SESSION_END | 房主确认/本机离开 | 移除访客投影；房主退出终止session，非自动迁移 |

### 基础鱼与自定义场景

必需鱼字段尽量小：`fishId, ownerDeviceId, appearance`。`fishId = ownerDeviceId + random-local-uuid`，本机持久保存；ownerDeviceId来自验证身份不是任意字符串。appearance支持标准`kind/palette/seed`或已校验素材`packageId/version/contentHash/assetId`。seed仅给固定已编译算法参数，不是脚本。场景的逻辑画布、基础背景色、元素id/transform/asset引用是核心；

开发者可在`extensions`下放反向域名命名空间数据（例如`org.example.seaweed:1`），不要求所有外观字段统一。

扩展必须声明版本、required标志和上限；未知optional扩展跳过/占位，已识别扩展仍严格校验自身schema；未知required扩展拒绝，不能以“任意JSON”突破内存/权限。自定义数据可广播但只有当前已编译/明确安装的解释器处理，没有远端eval、函数名到本地命令的任意映射。

### 所有权、join/leave和迁移

永久owner始终是原设备；房主只拥有本次访问的模拟权，不获得鱼资产所有权。访客join提交其本地鱼的外观描述，经房主验证后分配场景投影；一次session每device一条基础鱼（MVP），本地鱼在访问期间显示“参观中”而不并行向其他缸发布。切缸必须先leave再新join；掉线靠会话代次失效即可，不设计跨缸全局原子锁。访客离开后房主删该投影，访客回本地继续。房主离线不移交模拟权限；所有人结束访问。未来迁移需要新协议版本/显式handoff，不把它默认为v1功能。

## 3. 模拟、revision与时钟

房主用固定步长（候选50ms）模拟，render可15/20/30fps，network motion初始5Hz，三者分离。整数坐标`xq,yq∈[0,65535]`表示逻辑水域比例；有符号量化`vxq,vyq`单位为1/65535水域每秒，范围例如int16并在schema定义，朝向uint16一圈。屏幕按contain缩放/留边映射同一水域，UI控件不参与坐标。

用指定PRNG算法版本（候选PCG32或固定简单整数PRNG，实施时确定并测试）和seed产生游动目标，房主仍定期发送权威位置。不要只发随机种子就保证跨编译器浮点完全确定。访客按最近两份状态缓冲100–200ms插值，短暂外推≤500ms然后缓动/保持；重同步允许柔和纠正，投喂等离散结果依revision显示。慢设备可降低渲染帧率，不能拖住整个房间锁步。

场景revision只在外观/元素/鱼列表/投喂提交等持久到本次session的离散状态变化时递增；motion单独`motionSeq/tick`，不要5Hz游动撑爆场景增量日志。收到delta：`base==local`才应用，`revision<=local`忽略/回ACK，`base>local`请求快照，不无限存缺口。快照标`revision`并原子替换；motion引用高于当前场景revision则暂丢/请求同步，低于已删鱼revision不可复活鱼。

## 4. 重复、乱序、投喂幂等与恢复

FEED eventId在本次session全局唯一；房主按`(sessionId,from,eventId)`保留结果/高水位，重复只回原结果。MVP建议每sender单个未确认feed、递增eventCounter，最多重试3次且总时限5秒，过期不再申请同次喂食；每sender保存最后64个结果/已处理计数，窗口外旧counter直接拒绝`EVENT_TOO_OLD`，避免LRU淘汰后旧事件重新执行。限流候选每device每秒1次、房间每秒5次；结果丢失靠查询/快照，不生成新eventId重喂。跨房主重启sessionId/epoch改变，旧请求一律拒绝，无持久exactly-once承诺。

控制/快照需要应用ACK与有界重试（发送入队≠处理成功）；回ACK须表示校验并应用，不能在收到字节时就算完成。游动为latest-wins；chunk重复按offset/hash幂等。重连生成新transport generation，保持本地fishId，重新HELLO+snapshot，不自动恢复开麦；房主可从自己的本地checkpoint恢复自己鱼/场景，但旧访问者重新准入。重放旧session的feed、join和mic意图都不合法。

## 5. 长度与安全上限（协议默认候选）

普通信封UTF-8编码后≤1024B，JSON深度≤8，最多64个object字段/数组16项（专用有界snapshot元素按下述数量），string≤128B，ID≤96B，extensions合计≤2048B只出现在分块快照/manifest。单snapshot≤8KiB、最多4条鱼/32场景元素；超过则由房主裁剪可选装饰或拒绝该场景，不把包长无限上调。snapshot用有界chunk合成（内存总额8KiB），每包body≤协商后maxMessage减header。协商结果取本地编译限额和对方上限的较小值，不允许远端扩大本机预算。

丢弃非法UTF-8、重复关键键、NaN/Infinity、超范围整数、算术溢出、未知必需字段/能力、来源不符、跨房间与过期session。JSON字符串必须经编码器转义，不拼接好友昵称。加载器校验长度再分配/解析；SDK回调只做上限检查+复制到固定队列，借用指针不得跨回调保存。队列满有丢弃/错误计数，无阻塞等待音频线程。

信任边界：好友只是可申请访问，不等于可执行代码、可开麦、可写flash任意路径、可改房主场景。hash验证完整性不等于作者可信；运行包必须来自房主当前批准素材清单并通过白名单解码器。日志只记类型/大小/错误摘要，不输出凭据与语音内容。示例app-manifest中transportProfiles是能力声明，不意味着默认把两个adapter及其服务一起编入；构建装配只选择实际使用的一条，第一期默认peer-call。

## 6. JSON示例

[HELLO](examples/hello.json)是通用能力协商；[SCENE_SNAPSHOT](examples/snapshot.json)是独立鱼缸领域消息；[FEED_REQUEST](examples/feed.json)示范幂等ID。示例是逻辑消息，snapshot若超过协商单包限额要走分块，不应直接把文件当一个1024B网络包。示例身份是虚构，实际from由peer连接或Room可信来源绑定；snapshot示例为双板peer-call，4/3是产品上限，2/1为本次会话限制。素材hash由附带的微型规范fixture实际计算，见[素材包](04-assets.md)。
