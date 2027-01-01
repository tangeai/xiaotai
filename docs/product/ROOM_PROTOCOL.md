# 小钛多人对讲接口与协议

文档版本：V1.1  
文档状态：设备接入说明与服务端设计草案

更新日期：2026-09-08

设备开发以第 7 节的现行 API 路径和[交互规范](PRODUCT_INTERACTION_PROFILES.md#64-房间分配刷新)为准。
本仓库不包含服务端部署工程。下文的 `room-server` 拆分、Web API、数据库、租约时长和
容量设计是服务端方案，不能视为当前部署已实现的承诺；对接时应核对服务端版本。

## 1. 方案结论

多人对讲采用“Web 控制设备、设备接入 Room、服务端保存期望状态”的结构。登录用户在现有设备卡片中点击“多人对讲”，替该设备新建、加入或退出房间；浏览器不建立媒体连接，也不接收设备的 Room Token。

第一版使用统一房间模型：6 位数字房间号、可空的 4 位数字密码、单房最多 100 个在线连接。只要存在有效在线租约，房间持续存在；最后一台设备退出或失联后开始 24 小时空房计时，期间有人重新加入则取消，截止时仍为空才解散。房间安静但设备仍在线不算空房。

## 2. 与现有工程的融合

`tirtc-server-example/thing-connect` 已有以下基础：

- `user-server` 提供用户登录、设备列表和 H5 静态资源。
- `device-server` 提供设备身份和 MQTT Token。
- `internal/mqttc` 支持 MQTT 发布、ACK 和在线查询。
- 正式设备 Topic 为 `device/sn_{device_id}/cmd`、`notify` 和 `ack`。
- Redis 使用 `online:sn_{device_id}` 记录 MQTT 在线状态。
- 设备参考实现已有 TiRTC WHIP 适配能力及统一会话仲裁器。

新增 `room-server` 作为多人对讲领域唯一所有者。H5 文件继续放在 `user-server/static`，网关将 `/v1/room/*` 转发到 `room-server`。

```text
H5（user-server 静态页面）
       │ 用户 JWT + device_id
       ▼
room-server ──内部接口──> user-server（验证设备绑定关系）
     │  │  │
     │  │  ├── MySQL：房间、设备关系、租约、outbox
     │  ├──── Redis：限流和短期状态
     ├──────── MQTT：通知设备同步期望状态
     └──────── 探鸽 Room Token API

设备 ──设备 JWT──> room-server
设备 <── WHIP + JSON-RPC 0x2200 ──> 探鸽 Room
```

如果第一阶段不新增进程，房间领域也必须放在独立 `internal/room` 深模块中，Handler 仅负责鉴权、参数解析和响应转换。推荐独立服务，因为租约清理、空房解散和 outbox 都有独立后台生命周期。

### 2.1 设备媒体能力上报

设备使用正式设备 JWT（`mqtt_token`）调用 `POST /v1/device/profile`，通过
`profiles.stream`、`profiles.call` 和 `profiles.voip` 分别上报实时查看、设备通话和微信 VoIP 的
媒体方向与编码。请求中的场景分别完整替换已有数据。省略不支持的方向，空场景对象可清除
此前上报的字段。字段类型与当前板卡使用的媒体参数见[音视频合同](MEDIA_CONTRACT.md)。

多人对讲实际使用的音频编码、采样率和流编号由 Room Token 与会话协商确定。

## 3. 数据模型

### 3.1 `rooms`

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `id` | bigint | 主键 |
| `room_id` | varchar(64) unique | 内部 ID，永不复用 |
| `room_code` | char(6) unique | 用户可见房间号，按字符串处理 |
| `owner_user_id` | bigint | 创建账号 |
| `password_verifier` | varbinary(32) nullable | 无密码时为 NULL |
| `status` | varchar(24) | `waiting_join/active/empty_grace/closed` |
| `participant_limit` | smallint | 固定为 100 |
| `empty_deadline` | datetime nullable | 空房 24 小时截止点 |
| `first_joined_at` | datetime nullable | 首次成功入房 |
| `closed_at` | datetime nullable | 解散时间 |
| `version` | bigint | 并发版本 |
| `created_at/updated_at` | datetime | 审计时间 |

### 3.2 `room_code_registry`

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `room_code` | char(6) primary key | 通过唯一冲突完成原子占用 |
| `room_id` | varchar(64) | 当前房间 |
| `state` | varchar(16) | `active/cooldown` |
| `reusable_at` | datetime nullable | 解散 24 小时后可复用 |

使用密码学安全随机数生成候选房间号。不能先查询再插入，必须依靠主键冲突重试。房间号允许 `000001` 等前导零。

### 3.3 `device_room_assignments`

该表保存设备“应该在哪个房间”，用于离线执行和重连恢复。

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `device_id` | varchar(64) primary key | 一台设备同时只有一个房间 |
| `room_id` | varchar(64) nullable | 当前目标房间 |
| `owner_user_id` | bigint | 操作设备的账号 |
| `desired_state` | varchar(16) | `joined/left` |
| `assignment_version` | bigint | 每次新建、加入、退出递增 |
| `created_at/updated_at` | datetime | 状态时间 |

Web 退出房间时将 `desired_state` 更新为 `left`，不删除历史行。创建或加入时若设备已有有效房间关系，服务端拒绝请求；退出后才能写入新的 `room_id`。每次实际关系变化都递增版本。

### 3.4 `room_presence_leases`

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `room_id/device_id` | 联合唯一 | 当前房间连接 |
| `session_id` | varchar(64) | 每次连接生成的新代次 |
| `assignment_version` | bigint | 对应设备期望状态版本 |
| `state` | varchar(16) | `connecting/active/ended` |
| `lease_expires_at` | datetime | 15 秒续租，45 秒过期 |
| `updated_at` | datetime | 更新时间 |

MQTT 在线和 Room 在线是两个状态。`online:sn_{device_id}` 只说明设备连着 MQTT，不能用于房间人数和 24 小时生命周期。

### 3.5 `room_outbox`

事务内记录 `assignment_changed` 和 `room_closed`。后台 worker 提交后投递 MQTT，按事件 ID 去重并采用有界退避。数据库事务中不得等待 MQTT 或外部 HTTP。

## 4. 房间生命周期

```text
新建房间
  → waiting_join
       └── 首台设备 join_room 成功 → active

active
  └── 最后一个 active/connecting 租约结束或超时
       → empty_grace（empty_deadline = now + 24h）

empty_grace
  ├── 有设备重新加入 → active，清空 empty_deadline
  └── 到期仍无有效租约 → closed
```

创建后一直没有设备成功入房，也从创建时间开始计算 24 小时。空房任务锁定房间行，再次确认没有有效 `connecting/active` 租约后才能关闭。

是否发生 PTT、是否有人讲话、音量大小均不更新 `empty_deadline`。只有有效 Room 连接租约表示房间有人。

关闭房间时：

1. `status=closed`，停止签发新 Token。
2. 对仍指向该房间的设备关系更新为 `left` 并递增版本。
3. 写出 `room_closed` outbox。
4. 房间号进入 24 小时冷却。
5. 内部 `room_id` 永不复用。

24 小时通过动态配置 `room.empty_ttl` 管理，默认值为 24h。

## 5. Web 页面

现有 `user-server/static/devices.html` 的设备卡片从三个操作扩展为四个：

```text
实时 | 联系人 | AI 角色 | 多人对讲
```

点击后进入：

```text
/rooms?device_id={device_id}
```

建议新增文件：

```text
user-server/static/rooms.html
user-server/static/js/rooms.js
```

页面根据设备当前关系渲染：

- 无房间：显示“新建房间”和“加入房间”。
- 等待设备：显示房间号和“等待上线”。
- 设备忙：显示“设备忙，请稍后打开房间页或通过产品配置的本地入房入口重新连接”（物理按键是否映射入房由各产品 `product.json` 决定，非协议默认手势，详见[交互规范](PRODUCT_INTERACTION_PROFILES.md#64-房间分配刷新)与[小钛交互规约](../../products/companion/INTERACTION_SPEC.md#32-默认按键映射表)）。
- 正在连接：显示连接进度。
- 已加入：显示房间号、密码状态、在线人数和“退出房间”。
- 房间关闭：显示已解散并回到新建/加入入口。

页面可以每 3 秒轮询状态；未来使用 SSE/WebSocket 时，仍保留详情接口作为完整快照。

设备列表接口直接返回卡片需要的配置摘要，避免浏览器分别拉取角色列表和房间关系后自行拼接：

```json
{
  "device_id": "TIRZ00000001",
  "ai_role": {
    "role_id": "role_xxx",
    "role_name": "小钛伙伴",
    "state": "configured"
  },
  "room_summary": {
    "state": "not_joined",
    "room_code": null,
    "online_count": 0
  }
}
```

`ai_role.state` 取值为 `configured`、`unset` 或 `unavailable`。`user-server` 按设备当前 `role_id` 解析最新角色名称；角色改名后，下次刷新立即返回新名称。角色已删除或当前用户无权访问时返回 `unavailable`，不能继续返回浏览器缓存的旧名称。

## 6. Web API

所有 Web 接口使用用户 Bearer JWT，服务端从 JWT 取用户 ID，并重新验证 `device_id` 绑定当前用户。

### 6.1 查询设备当前房间

```http
GET /v1/room/web/device/{device_id}
```

返回设备在线状态、期望状态、执行状态、房间号、密码模式、在线人数和版本。

### 6.2 替设备新建房间

```http
POST /v1/room/web/device/{device_id}/create
```

```json
{"password":"0573"}
```

无密码传空字符串。服务端在一个事务中创建房间、占用房间号、将设备关系写为 `joined` 并写 outbox。接口不向 Web 返回 Room Token。

### 6.3 替设备加入房间

```http
POST /v1/room/web/device/{device_id}/join
```

```json
{"room_code":"028615","password":"0573"}
```

服务端校验房间状态、密码、用户与设备关系和容量预期。设备原来在其他房间时，原子更新到新房间；实际媒体切换由设备串行执行。

### 6.4 替设备退出房间

```http
POST /v1/room/web/device/{device_id}/leave
```

请求可以携带当前 `room_id/assignment_version` 防止旧页面退出新房间。事务中更新为 `left` 并写 outbox。

## 7. 设备 API

设备接口使用设备 Bearer Token，目标设备 ID 只能来自 Token，不能由请求体指定。

### 7.1 查询期望状态

```http
GET /v1/call/group/device/assignment
```

```json
{
  "code":200,
  "data":{
    "desired_state":"joined",
    "room_id":"xiaotai_room_01JXYZ",
    "room_code":"028615",
    "assignment_version":14
  }
}
```

密码和 Room Token不在该响应中返回。

### 7.2 获取连接 Token

```http
POST /v1/call/group/device/connect-token
```

```json
{"room_id":"xiaotai_room_01JXYZ","assignment_version":14,"session_id":"uuid"}
```

服务端再次验证设备期望关系、房间未关闭和 100 人容量，预占 `connecting` 租约，再使用服务端 AppId/AppSecret 调用探鸽 Room Token API。只向该设备返回短期 `peer_id/token/expires_at`。

### 7.3 上报连接状态和续租

```http
POST /v1/call/group/device/presence
```

```json
{
  "room_id":"xiaotai_room_01JXYZ",
  "session_id":"uuid",
  "assignment_version":14,
  "state":"joined"
}
```

允许 `connecting/joined/suspended/left/connect_failed`。`joined` 创建 45 秒租约，设备每 15 秒续租。旧 `session_id` 或旧版本的上报不能覆盖新状态。

## 8. MQTT 协议

数据库中的设备期望状态是事实源，MQTT 只用于及时唤醒设备同步。通知中不携带 Room Token。

### 8.1 房间关系变化

Topic：`device/sn_{device_id}/cmd`，QoS 1，需要 ACK。

```json
{
  "type":"room_assignment_changed",
  "request_id":"uuid",
  "assignment_version":14,
  "expires_at":1788800000
}
```

设备收到后 ACK，然后调用期望状态接口。重复或乱序消息按更大的 `assignment_version` 处理。

### 8.2 房间关闭

Topic：`device/sn_{device_id}/notify`，QoS 1。

```json
{
  "type":"room_closed",
  "room_id":"xiaotai_room_01JXYZ",
  "assignment_version":15
}
```

设备不通过启动、MQTT 重连、Token 刷新、音频焦点释放或周期定时器兜底查询 assignment。查询入口仅限于三类显式事件：收到 `room_assignment_changed`；`touch-full` 用户打开「多人对讲」页；以及在产品 `product.json` 显式配置了物理入房按键映射且硬件声明对应按键时，未连接状态下触发该已映射入房按键（协议层不预设具体按键手势）。离线期间错过通知由下一次显式入口恢复，不要求平台在订阅后重投状态。已连接房间后的 presence 租约心跳继续按 `heartbeat_seconds` 执行。

## 9. Room 信令

设备拿到短期凭证后：

```text
TiRtcWhipConnect(peer_id, token)
  → 连接就绪
  → 10 秒内以命令 0x2200 发送首个带 id 的 join_room Request
  → room_snapshot 初始化成员列表
  → participant_joined/left/mic_state_changed 增量更新
  → 退出时发送不带 id 的 leave_room Notification
  → 关闭连接并释放资源
```

默认 `mic_state=off`。本机 PTT 按下后开启采集和上行并同步 `speaking`，松开后关闭上行并同步 `off`。多人可以同时为 `speaking`，不实现麦权接口。

## 10. 设备会话仲裁

新增 `ROOM` 会话类型和局部状态：

```text
IDLE
  → SYNCING
  → WAITING_IDLE
  → FETCHING_TOKEN
  → CONNECTING
  → JOINING
  → JOINED
  → LEAVING
  → IDLE
```

房间分配与媒体连接分别管理，其他业务结束不能触发 assignment 查询。
`touch-full` 接听一对一来电后结束本地房间媒体，通话结束回首页，按产品策略 `resume_room_after_call`（框架默认 `false`）不在后台自动恢复；用户再次打开多人对讲页时才刷新并连接。

若产品在 `product.json` 中显式配置了物理按键入房映射且硬件声明了对应按键，则在未连接时通过该已映射入口按[交互规范](PRODUCT_INTERACTION_PROFILES.md#64-房间分配刷新)触发一次分配刷新并入房。协议不硬编码默认物理手势，未映射物理入房键的产品（如小钛与无屏语音示例 `voice-companion` 默认清单）通过触摸页、Web 端或协议对齐后的语音入房进入；Web 取消分配后不得恢复原房间。

每次连接生成新的 `session_id` 和 `SessionArbiter generation`。SDK 回调、HTTP 结果、MQTT 和定时器事件都必须核对当前代次，避免旧连接关闭新房间。

## 11. 容量和并发

- 获取 Token 前在事务中预占一个 `connecting` 租约。
- 房间容量统计有效 `connecting + active` 租约，达到 100 后拒绝新连接。
- 同一设备同一时刻只能有一个有效房间租约。
- Token 获取或连接失败时结束预占；超时任务也会清理。
- 设备关系使用设备唯一行、行锁和 `assignment_version` 串行更新。
- 创建或加入时发现设备已有其他有效房间关系，直接拒绝并要求先退出。
- 房间关闭和 Token 签发锁定同一房间记录。
- 设备退出当前房间并结束旧连接后，才能创建或加入其他房间。

## 12. 密码与安全

- 房间号和密码只接受 ASCII 数字并按字符串处理。
- 密码为空时 `password_verifier=NULL`。
- 4 位密码使用服务端 pepper 参与的 HMAC-SHA256，输入包含 `room_id`，不存明文。
- 同一设备连续输错 5 次锁定 10 分钟。
- 加入接口按用户、设备、IP 和房间号限流，防止遍历 6 位空间。
- Web 永远不接收目标设备的 Room Token。
- 设备不保存 AppSecret，服务端每次验证关系后签发短期 Token。
- AppSecret、pepper、Room Token、设备密钥、明文密码和完整鉴权头不进入日志。

## 13. 后台任务

`room-server` 持有以下可取消 worker：

- `lease-expirer`：处理 45 秒过期租约，必要时启动 24 小时空房计时。
- `empty-room-closer`：关闭到期仍为空的房间。
- `code-recycler`：处理房间号冷却记录。
- `outbox-dispatcher`：可靠发送 MQTT 通知。

服务重启后全部任务从数据库时间字段恢复，不能依赖内存定时器。readiness 应覆盖 MySQL、Redis、MQTT 和签发 Token 所需配置。

## 14. H5 原型调整

原型需要展示完整 Web 路径：

1. 设备卡片包含“实时、联系人、AI 角色、多人对讲”，显示设备 ID、当前 AI 角色名称和多人对讲状态摘要；型号、硬件标签、编解码格式和旋转角度通过右上角“更多 → 设备信息”查看。
2. 右上角“•••”先显示与现有小程序一致的“修改设备名称、设备信息、解绑设备、取消”操作面板。
3. 点击多人对讲进入所选设备的页面。
4. 未加入状态提供“新建房间”和“加入房间”。
5. 新建可选择空密码或 4 位密码。
6. 加入输入 6 位房间号和按需出现的密码输入。
7. 已加入状态显示房间号、设备状态、在线人数和“退出房间”。
8. 生命周期文案显示“房间连续无人在线 24 小时后自动解散”。

## 15. 配置与迁移

新增配置：

```text
room.participant_limit = 100
room.empty_ttl = 24h
room.presence_heartbeat = 15s
room.presence_lease = 45s
room.code_cooldown = 24h
room.command_ttl = 20s
room.token_timeout = 5s
```

Schema 改动同时进入有序迁移和 `thing-connect/scripts/schema.sql`。新增服务同步更新 Nginx、Supervisor、服务发现、配置示例和健康检查。密钥只通过部署密钥注入。

## 16. 测试与验收

### 服务端

- `stream/call/voip` 三个场景可以保存不同媒体能力；设备互呼和多人对讲都只读取 `call`，缺少场景时不会静默借用其他场景。
- 下行多格式数组按优先级保存并参与协商；非法格式、重复值、`none` 混用或非 `0/90/180/270` 旋转角度被拒绝。
- 6 位房间号并发唯一、前导零和冷却复用。
- 空密码、4 位密码、错误锁定和限流。
- Web 用户越权和跨账号设备拒绝。
- 重复加入当前房间和重复退出不改变关系；已有房间时重复创建或加入其他房间会被拒绝。
- 100/101 容量边界。
- 房间关闭与新连接并发。
- 在线租约持续超过 24 小时但无人讲话时房间不关闭。
- 最后一个租约失效后 24 小时关闭，期间重连取消关闭。
- 服务重启后租约、截止时间和 outbox 恢复。

### 设备

- 在线设备收到通知、ACK 并同步期望状态。
- 离线设备上线后自动执行新建/加入/退出结果。
- 重复和乱序通知不产生双连接。
- AI/CALL/VOIP 中断房间媒体时保留平台分配；通话结束后是否自动恢复房间服从产品策略 `resume_room_after_call`（框架默认 `false`，不自动恢复）。
- Web 已退出时业务结束后不会错误恢复旧房间。
- 多设备同时 PTT 均可上行。
- 旧 TiRTC 回调不能终止新 generation。

### Web

- 四个设备功能入口正确显示。
- 设备卡片只显示关键状态；完整媒体能力可从“更多 → 设备信息”按场景查看。
- 新建、加入、状态、退出完整可用。
- 密码输入和错误状态清晰。
- 页面刷新后从服务端恢复真实状态。
- 移动端宽度和登录过期处理正确。

## 17. 实施顺序

1. 建立房间领域、Schema、生命周期和并发测试。
2. 完成 Web 新建、加入、查询和退出 API。
3. 完成设备期望状态、Token、presence 和 MQTT outbox。
4. 调整 `devices.html`，增加多人对讲入口和房间页面。
5. 在 Linux C/Python 参考实现接入 Room 状态机与 PTT。
6. 完成探鸽 WHIP 和 JSON-RPC 0x2200 联调。
7. 移植小钛固件并验证 AI/通话切换。
8. 进行 100 台、弱网、24/72 小时和灰度测试。
