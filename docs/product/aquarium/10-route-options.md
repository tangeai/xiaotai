# MVP连接路线：先双板验证，保留总四台扩展

> 当前首版已经转为仅本地开发的一对一访问；以下保留长期设计与历史调查基线。实际已实现范围、运行命令、协议差异及未验证项以 [当前首版](11-local-mvp.md) 为准；多人/图片包不在本轮实现，未提交或部署。

早期允许在一对一/多人中按证据选路；最新本轮明确只做一对一，先用内置包完成双板验证；多人目标仍为包含房主共4台、最多3访客。本轮已获仅本地实现授权，但不代表实板验证已完成；没有提交、推送或部署授权。

| 维度 | 一对一双板（推荐MVP） | 多人Room（扩展路线） |
|---|---|---|
| 现有控制面 | accepted好友检查、audio call请求/接听/拒绝/挂断可复用 | assignment/connect-token/presence、connecting预占/容量/租约已有；好友批准适配需补 |
| 同连接语音与data | SDK命令与音频均基于同一connection；ESP/Beken命令handlers、P4消息发送已有包装 | 语音混音路径已有；任意app-data广播/定向到成员的公开契约未证实 |
| 需要新增验证 | 同连接双向命令实际送达、包长/顺序/丢包、音频并行、闭麦与重连 | 除左侧外，还要查清广播/可信成员来源、全房限流、3/4台互听及准入并发 |
| 可靠性 | 不把SendCommand成功当对端处理；控制ACK+有界重试、eventId、revision恢复 | 相同应用语义；Room转发新增跳数/队列，仍须验证 |
| 最小成本 | 2条鱼、1位访客、每端1个peer连接；无新多人转发依赖 | 每端1条到Room连接；房主不用转发音频，内容仍端上持有 |

代码依据：[S3/S3b](05-evidence.md)说明普通call只允许一个接听者；[F7/F8/F8b/F8c](05-evidence.md)说明连接命令/消息接口及adapter；[S5–S10](05-evidence.md)说明多人房间与混音控制面。以上是接口/源码事实，不是可靠性、性能或声音成绩。

## 第一期开工前的最小探针

先在两台受支持带屏设备上建立`call_type=audio`的一对一会话；确认实际connection相同，在此连接交换带nonce的命令并同时送音频。复用本机上行门控：入场/重连先闭麦，只由本地按钮打开；不因call默认媒体初始化路径而自动开麦，不采集摄像头。只改设计没有运行此探针，步骤见[验证清单](08-transport-validation.md)。

如果peer命令通道/音频并行也不满足要求，应记录失败并比较Room契约，不把推荐写成必然更快或保证可用。Room广播已经获得契约和真实验证时，也可直接选择Room双板MVP，再扩到总四台；不得仅为迁就文档预设而弃用更成熟的现有能力。

## 保持可升级，不绑定死业务状态机

`app_host`提供session、peer身份、send/receive、pressure、mic-local-action接口；`peer_call_adapter`与`room_adapter`实现它。aquarium核心只识别sessionId/epoch、authority与成员，不导入一对一call状态结构。应用信封与素材hash不变，换adapter即可复用领域回放；信令寻址/批准规则仍由对应控制面负责，不能转发或共享设备token。

`maxParticipants=4/maxVisitors=3`是产品总上限；双板profile协商`maxSessionParticipants=2`、`maxSessionVisitors=1`，额外设备立即busy/ROOM_FULL，不虚构MVP已经有四人房。多人profile最多协商4/3。示例snapshot给出peer-call与2/1本次会话限制，同时保留4/3产品上限；Schema约束两者不矛盾。

## 分阶段

1. 第一期：内置基础包；双板peer-call最小闭环与故障验证；默认闭麦、数据语音并行、无视频。
2. 多人扩展：独立完成Room数据契约验证与好友批准/容量适配，3台互听后总4台；第5台拒绝及最后一席竞争。可与第二期素材能力分别验收，不要求二者一起上线。
3. 第二期素材能力：图片包/hash缓存/低优先级RTC缺资源分发，在已验证的peer或Room adapter上复用。
4. 脚本仅后期独立研究，不作为第一期依赖。
