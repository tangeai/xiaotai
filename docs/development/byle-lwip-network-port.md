# 小钛 × 百里 ACE86S：杰理 lwip 网络适配调研与改造方案

> 状态：**已实施**——网络底座、BLE 配网、HTTP/MQTT/NTP 已编入首版固件
> （2026-11-30，见 [`byle-baseline.md`](byle-baseline.md)）。· 2026-11-29 起稿
> 范围：只回答"xiaotai 的网络操作要在杰理 lwip 上怎么改"，以及由此决定的移植方案。
> 音频/板级/构建见 `byle-br28-port-plan.md`；TiRTC 预编译包与 select 根因见
> `F:\探鸽\TiRTC-根因攻坚全记录.md`。

## 0. 结论（先看这五条）

1. **改造面比预想小**：xiaotai 自己写 socket 的只有两处——配网
   (`xiaotai_network.c`) 和平台客户端 (`xiaotai_platform_client.c`)。H5 对讲、
   AI、呼叫、房间的**全部网络流量都在 TiRTC 里**，而 TiRTC 的 byle 适配
   （`byle_select_shim` + `plat_byle.c` OSAL）已完成，`TiRtcInit/Start` 实板 PASS。
   注意：设备上跑的还是旧库，**shim 版两库尚未做设备回归**（下一步第一件事）。
2. **杰理 lwip 不可重编**：只有 `lwip_2_1_3_byle.a` + `lwip_port.a`，配置固化。
   适配只能是"按它的语义写代码"，不能"改它"。
3. **三条硬约束**：① 禁止 `select`/`poll`（分叉丢锁，已 IR 定案）；② 一条 socket
   一个任务一个阻塞点；③ `SO_RCVTIMEO/SO_SNDTIMEO` 传 **int 毫秒**，不是
   `struct timeval`——这是移植时最容易踩且最难查的坑。
4. **网络形态选 BSD socket（`lwip_*`），不用 `sock_api`**：xiaotai 与 TiRTC 都是
   fd 语义；`sock_api` 的 `struct sock_hdl*` 句柄与两者都不兼容。杰理自家
   `sock_api` 库与 BSD socket 库可共存（都走 netconn）。
5. **RAM 是真瓶颈，不是 CPU**：lwip 的 pbuf 池与 TCP 缓冲是静态开销，TiRTC 每个
   `rtc_thread` 32 KB 栈；xiaotai 在 BK7258 上靠 PSRAM 撑起的 40 KB Opus 线程栈
   **在 BR28 必须消失**（编解码改由百里 audio 框架的常驻任务承担）。

## 1. 杰理 lwip 的"独家适配"事实清单

### 1.1 交付形态

| 项 | 事实 | 依据 |
|---|---|---|
| 网络栈 | `lwip_2_1_3_byle.a`（2.1.3 分叉）+ `lwip_port.a` | `apps/bylesdk/net_app/net/lwip_2_1_3/` |
| 配置 | `port/lwipopts.h` 只读，编译期固化 | 同上 |
| OS 绑定 | uC/OS-II：`os_q/os_sem/os_mutex/os_task_create/os_time_dly` | `lwip_port.a` 导入表、`sys_arch.c` IR |
| 网卡 | `wifi_driver_bk7238`（UART 2 Mbps 透传）+ `lnwifi.a`，netif/DHCP 在 BR28 侧 | `net_app/wifi/` |
| 双形态 | `byle_bsd_socket_en=0` 走杰理 lwip；`=1` 走 ESP8266/ML307 AT socket | `src/byle_studio_cfg.h:743` |
| 本项目 | **`byle_bsd_socket_en=0`**（ACE86S + BK7238 模组） | 同上 |

### 1.2 固化的关键参数（决定预算与行为）

| 参数 | 值 | 影响 |
|---|---|---|
| `LWIP_SOCKET` / `LWIP_NETCONN` | 1 / 1 | BSD socket 可用 |
| `LWIP_SO_SNDRCVTIMEO_NONSTANDARD` | **1** | 超时是 int ms，**不是 timeval** |
| `NETIF_MTU` / `TCP_MSS` | 1240 / 1200 | 单包小，HTTP 头无影响 |
| `TCP_WND` / `TCP_SND_BUF` | 32×MSS ≈ 38 KB | 每连接窗口上限 |
| `MEMP_NUM_TCP_PCB` | 20 | 并发 TCP 上限 |
| `MEMP_NUM_UDP_PCB` | 16 | 并发 UDP 上限 |
| `MEMP_NUM_NETCONN` | **55**（20+16+16+3） | 全局 socket fd 上限 |
| `PBUF_POOL_SIZE` | 120（≈147 KB 静态池） | 固定 RAM 开销 |
| `TCP_LISTEN_BACKLOG` | 0 | 服务端 accept 队列很浅 |
| `LWIP_TCP_KEEPALIVE` | 0 | `SO_KEEPALIVE` 无效；杰理另给 `TCP_KEEPALIVE`(0x02) |
| `LWIP_IPV6` | 关闭（除非 `CONFIG_LWIP_IPV6_ENABLE`） | 只有 IPv4 |
| DNS | `LWIP_DNS=1`，但**服务器在 `setup_dns()` 里写死** 114/223/8 | DHCP 下发的 DNS 不用 |
| `IP_NAPT` | 0 | 不做 NAT 转发 |

### 1.3 与标准 lwip 的行为差异（移植时的坑）

| # | 差异 | 后果 | 对策 |
|---|---|---|---|
| N1 | `SO_RCVTIMEO/SO_SNDTIMEO` 只取 `*(int*)optval`（IR `sockets.ll` 4102/4101 分支实证） | 传 `struct timeval{1,0}` 会被读成 **1 ms**，MQTT/NTP 读循环空转 100% CPU | 统一走 `xiaotai_net_set_recv_timeout(fd, ms)` 传 int |
| N2 | `SO_CONTIMEO` 标注 Unimplemented；`connect()` 只能等协议栈 SYN 重传 | 服务器不可达时阻塞数十秒 | 非阻塞 connect + 单 fd 探测（TiRTC 内部用 `byle_select_shim`，xiaotai 用自带探测） |
| N3 | `lwip_select/poll` 的 `select_cb_list` 丢锁 | 多 waiter 高频事件下**无声复位** | 全树禁用；TiRTC 走 shim，xiaotai 走阻塞 recv/自带探测 |
| N4 | `SO_KEEPALIVE` 无效 | NAT 表项老化后连接"假活" | MQTT PINGREQ + TCP_KEEPALIVE + GWKA 三件套 |
| N5 | DNS 服务器写死，`dns_setserver` 后才可用 | 离线配网后首次解析失败 | 网络就绪事件里由平台补 `dns_setserver`（可加 DHCP 选项） |
| N6 | `TCP_LISTEN_BACKLOG=0` | 本地 HTTP 服务端连接易丢 | byle 不需要本地 server（配网走 BLE） |
| N7 | `PBUF_POOL` 120 × ~1.25 KB 静态 | 挤占内部 RAM | 音频/视频缓冲不得再按 PSRAM 预算写 |

### 1.4 两套 socket API 的取舍

| | BSD socket（`lwip_*`） | `sock_api`（`sock_reg/sock_recv`） |
|---|---|---|
| 句柄 | `int fd` | `struct sock_hdl *` |
| 超时 | `SO_RCVTIMEO` int ms（坑） | `sock_set_recv_timeout(ms)` 直接 ms |
| 连接超时 | 需自己实现 | `sock_set_connect_to(sec)` 内建 |
| 与 TiRTC 共用 | ✅ 同一套 fd | ❌ 类型不通 |
| 杰理库生态 | mbedtls 用 sock_api；mqtt.a/http_cli 用 sock_api | ✅ |
| 结论 | **xiaotai 自身代码用它** | 只在调用杰理预编译库时被动使用 |

两者共用同一 netconn 层，混用不冲突；不要试图在 xiaotai 代码里把 fd 转成
`sock_hdl`。

### 1.5 杰理自家网络库的实测用法（决定"哪些能直接用"）

| 库 | socket 形态 | 结论 |
|---|---|---|
| `mqtt/mqtt.a` | `sock_reg/sock_recv/sock_send` | 安全，但协议能力弱（QoS0/1 基础） |
| `http/http_cli_byle.a` | `sock_api` + `NetSock_Sel` | 安全，可做 HTTPS |
| `websocket/websocket_byle.a` | **`lwip_select` 直调** | ⚠️ 不能直接用于本项目 |
| `web_socket/websocket.a` | `sock_api` | 安全（固件链接顺序里排在 `websocket_byle.a` 之前） |
| `mbedtls_2_26_1_byle.a` | 内部 `sock_api_net.c`（`sock_select`） | 安全，TLS 可用 |
| TiRTC 两库（`xiaotai_tirtc/lib`） | `lwip_*` + `byle_select_shim` | ✅ 已按 shim 重建，导入表无 `lwip_select` |

## 2. xiaotai 网络资产盘点

| 模块 | 文件 | 现实现 | byle 策略 |
|---|---|---|---|
| TiRTC 信令/媒体 | 平台包，`platforms/<p>/third_party/tirtc` | 预编译 `libTiRTC.a` | **直接换 byle 两库**，接口不变 |
| 服务发现/鉴权/HTTP | `xiaotai_platform_client.c` (1594 行) | BK `webclient` + 自研 JSON | 移植；HTTP 传输换实现 |
| MQTT（绑定 + 常驻） | 同上（`mqtt_*` 段） | 自研，BSD socket | **保留自研**，改超时/连接/DNS |
| NTP | 同上 `synchronize_clock()` | 自研 UDP + `SO_RCVTIMEO` | 保留，改 int ms + RTC 落盘 |
| Wi-Fi 配网 | `xiaotai_network.c` (675 行) | BK STA + AP 门户 | **重写为 BLE AA55 配网** |
| 本地 HTTP 门户 | 同上 | `socket/bind/listen/accept` | 删除（byle 无 AP 门户） |
| 设备鉴权密码学 | 同上 | `pbkdf2_sha256` + mbedtls HMAC | 复用；mbedtls 用百里 2.26.1 |

关键结论：

- **没有 HTTPS、没有 DTLS/SRTP**。xiaotai 的服务地址全是 `http://`，TiRTC 包只
  接受 `http://` 且走 KCP 明文（`SMALL_MEM_NO_DTLS`，与 BK7258 现有产品一致）。
  因此"杰理 lwip + mbedtls 的 select 链"在本项目里**不进入关键路径**，唯一用到
  mbedtls 的是 HMAC/SHA/PBKDF2（纯计算）。
- 唯一用到 `select` 语义的是 TiRTC 内部，已由 shim 改道；xiaotai 自身代码
  `git grep` 零 `select/poll` 调用。

## 3. 网络适配设计

### 3.1 新增一层薄端口（唯一的平台网络差异点）

```
platforms/byle/runtime/net/
├── xiaotai_net_port.h     # 连接/超时/DNS/IP 查询的小接口
└── xiaotai_net_port.c     # 全部 lwip 语义差异收口在这里
```

```c
/* 语义对齐杰理 lwip，调用方不再直接写 setsockopt */
int  xiaotai_net_set_recv_timeout(int fd, unsigned ms);   /* int ms，非 timeval */
int  xiaotai_net_set_send_timeout(int fd, unsigned ms);
int  xiaotai_net_connect_timeout(int fd, const struct sockaddr *sa,
                                 socklen_t len, unsigned ms); /* 非阻塞+探测 */
int  xiaotai_net_wait_readable(int fd, unsigned ms);      /* 单 fd 探测，非 select */
bool xiaotai_net_wait_ready(unsigned timeout_ms);          /* netif 就绪 + IP */
int  xiaotai_net_get_ip(char *out, size_t cap);
int  xiaotai_net_set_dns(void);                            /* 必要时补 dns_setserver */
```

实现要点：

- `set_*_timeout` → `setsockopt(..., &ms_int, sizeof(int))`；
- `connect_timeout` → `lwip_fcntl(fd, F_SETFL, O_NONBLOCK)` → `connect()` →
  单 fd 可读/可写探测（10 ms 步进）→ `getsockopt(SO_ERROR)` 判结果 → 恢复阻塞；
- **探测函数不要链接 TgSysAdpt**：TiRTC 的 `byle_select_shim` 属于 TiRTC 构建树
  （`libplatform.a`），xiaotai 平台不链它。把同款 `MSG_PEEK|MSG_DONTWAIT` /
  `SO_ERROR` 探测逻辑收进 `xiaotai_net_port.c`（约 80 行，用 `os_time_dly(1)` 步进），
  保持"绝不调用 `lwip_select`"这一条即可；
- `wait_readable` → 上述单 fd 探测；**不进入 lwip_select**；
- `wait_ready` → 等 `netif_default` 且 `ip4_addr_isany` 为假（byle 在 DHCP 成功后
  才 `Init_LwIP`，可直接以 `xiaotai_network_ready()` 为准）。

### 3.2 五条使用规约（写进平台 README，评审时逐条检查）

1. **等待原语白名单**：阻塞 `recv`（配 int-ms `SO_RCVTIMEO`）或
   `xiaotai_net_wait_readable`（自带的单 fd 探测）。禁止 `select/poll`（含
   `lwip_` 前缀），也**不要**为了省事去链 TiRTC 的 `byle_select_shim`。
2. **一连接一任务一阻塞点**：MQTT 常驻任务只阻塞在 MQTT fd；HTTP 请求在调用者
   任务内串行完成；NTP 一次性。禁止"一个任务轮询多个 fd"的 POSIX 习惯。
3. **编译期钉死**：`xiaotai_net_port.h` **在包含 lwip 头之后**放：
   ```c
   #pragma GCC poison select poll lwip_select lwip_poll
   ```
   仅对 `platforms/byle` 生效；确需等待时只允许白名单里的两个原语。
4. **fd 预算**：常驻 = MQTT(1) + TiRTC 信令(1) + TiRTC 媒体 UDP(1) + TURN(0-1)，
   瞬时 = HTTP(1) + NTP(1) + DNS(1)，峰值 ≤ 8，远低于 55。
5. **空闲保活三件套**：MQTT PINGREQ（30 s 空闲）/ `TCP_KEEPALIVE`（若实测有效）/
   GWKA 25 s 网关探针（`gw_keepalive.c`，修掉 `×10` bug）。

### 3.3 逐模块改造要点

**MQTT（保留自研）**

- `transport_read/write` 保持不变（BSD socket）。
- `connect_mqtt_socket()`：`SO_RCVTIMEO` 改 int ms；连接加
  `xiaotai_net_connect_timeout(fd, ..., 5000)`；`getaddrinfo` 失败时重试一次并
  在 500 ms 后重试（DNS 可能尚未就绪）。
- `mqtt_read_frame()` 的 `errno == EAGAIN/EWOULDBLOCK/ETIMEDOUT` 判断在杰理 lwip
  下成立（netconn 超时映射为 `ERR_TIMEOUT`→`ETIMEDOUT`），保留。
- 发送侧：杰理 `lwip_send` 在 `TCP_SND_BUF` 满时阻塞等待 mbox；`send_all` 的
  `sent<=0` 直接失败会丢连接，改为对 `EAGAIN/EWOULDBLOCK` 重试（最多 1 s）。

**HTTP（二选一，推荐自研薄客户端）**

| 方案 | 优点 | 缺点 |
|---|---|---|
| A. 杰理 `http_cli_byle.a` | 现成、支持 HTTPS、分块 | 回调式 API 与现有 `webclient_*` 差异大，需重写 1594 行调用面；TTS 大包流式要另接 |
| B. 自研薄 HTTP/1.1（推荐） | 与 BK 版语义一一对应（GET/POST/Content-Length/chunked），代码 ~400 行，全部可控 | 不支持 HTTPS（当前也不需要） |

推荐 B：`xiaotai_platform_client.c` 里只把 `webclient_*` 的 8 个调用点换成
`xiaotai_http_*`，业务逻辑零改动。若后续服务端强制 HTTPS，再切 A（`http_cli`
走 mbedtls，安全）。

**NTP**

- `SO_RCVTIMEO` 改 int ms（2000）。
- `bk_rtc_settimeofday` → byle `rtc_set_time`/`sys_time` 写入；保留"回读校验"。
- 首次解析失败时用 IP 直连兜底（可选：`203.107.6.88` 阿里 NTP），避免 DNS 未就绪
  导致绑定失败。

**配网（重写）**

- 删除 AP/portal/socket server 约 500 行。
- `xiaotai_network_start()`：调用百里 `wifi_on()`/`wifi_enter_sta_mode()`（或复用
  v10 的 BLE AA55 流程），注册 `wifi_set_event_callback`，在
  `WIFI_EVENT_STA_NETWORK_STACK_DHCP_SUCC` 置 ready。
- `xiaotai_network_enter_provisioning()`：触发百里 BLE 配网模式（语音提示
  "进入配网模式"），不再开热点。
- 产品侧 `headless-key` profile 的"手机门户配网"文案需按平台改：byle 用百里 App/
  BLE 工具配网，**这是产品行为差异，需在 variant 文档里显式声明**。

**时间/存储/日志**

- `xiaotai_time.c`：`rtc` → byle `sys_time`/RTC 驱动；保留 AON 断电保持语义。
- `xiaotai_storage.c`：BK EasyFlash → byle `syscfg`/`vm`（需确认可用分区与掉电安全）。
- `xiaotai_log.c`：`BK_LOGI` → `printf`（UART PA6 @1M），关掉高频诊断。

## 4. byle 平台目录与文件级改造清单

```
platforms/byle/
├── README.md                     # 平台职责 + 五条网络规约
├── runtime/
│   ├── include/                  # 从 beken 复制并按需删减（ui/touch/video 不建）
│   └── src/
│       ├── xiaotai_app.c         # 复制 beken 版；保留 XIAOTAI_HEADLESS；删触摸/视频分支
│       ├── xiaotai_audio.c       # 重写采集/播放为百里 audio_way + ADC/DAC（不用 40KB Opus 栈）
│       ├── xiaotai_tirtc.c       # 复制 beken 版；生命周期/回调表不变，OSAL 走 byle_osal
│       ├── xiaotai_platform_client.c  # 移植：HTTP→xiaotai_http、MQTT 改超时、NTP 改 int ms
│       ├── xiaotai_network.c     # 重写：BLE AA55 配网 + netif ready
│       ├── xiaotai_storage.c     # 存储后端替换
│       ├── xiaotai_time.c        # RTC 替换
│       ├── xiaotai_metrics.c/xiaotai_console.c/xiaotai_log.c  # 轻量保留
│       └── net/xiaotai_net_port.c # 新增（§3.1）
├── src/
│   ├── xiaotai_onboard_audio.c   # ADC MIC_0 差分 → DAC H1，音量/MUTE 走百里 API
│   ├── xiaotai_headless_ui.c     # 复制 beken 无屏版；LED/提示音映射到百里
│   └── xiaotai_key_input.c       # 单键：短按 primary / 双击 quick-call / 长按 PTT
├── third_party/tirtc/            # 两库 + tiRTC.h + manifest（来源 xiaotai_tirtc/lib）
└── tools/                        # 转调百里 make + 版本身份

boards/byle/ace86s-baseboard-v3/
├── board.json                    # platform=byle,target=br28,capabilities=audio/buttons/wifi/aec/kws
└── README.md

firmware/byle/br28/ace86s-xiaotai/ # 百里工程侧挂载点（genFileList.c/include_dir.c/include_lib.c）
```

**删除/不建**：`xiaotai_video.c`、`xiaotai_touch*.c`、`xiaotai_ui_hit_test.c`、
`xiaotai_eyes_ui.c`、`xiaotai_bk_wifi_hooks.c`、`xiaotai_probe.c`。

### 4.1 参照板：mgkfb（`XIAOTAI_HEADLESS=TRUE`）

`firmware/beken/bk7258/mgkfb-bk7258-xiaotai/ap/CMakeLists.txt` 已经跑通"无屏/按键"
组合，byle 直接照抄这套裁剪方式：

```cmake
set(XIAOTAI_HEADLESS TRUE)
# mgkfb 还关了设备呼叫与多人房间；byle v1 建议同样先关，P4 后再开
set(XIAOTAI_FEATURE_DEFINITIONS XIAOTAI_DISABLE_DEVICE_CALL=1 XIAOTAI_DISABLE_GROUP_ROOM=1)
```

运行时 CMake 在 `XIAOTAI_HEADLESS` 下会：

- 移除 `xiaotai_ui.c`、`xiaotai_button.c`、全部 touch 文件、板级 display/touch；
- 追加 `xiaotai_headless_ui.c`、`xiaotai_key_input.c`、板级 `board_indicator.c`，
  以及 `product/interaction/src/xiaotai_key_gesture.c`。

**单键不需要新写手势算法**：`xiaotai_key_gesture.c` 已实现 20 ms 采样的
短按/双击(320 ms)/长按(700 ms)，`xiaotai_key_sample()` 支持双击、
`xiaotai_key_sample_single()` 关闭双击。byle 的 `xiaotai_key_input.c` 只需把
"3 键循环"改成"1 键 + 短/双/长"三分支。

**OSAL 映射**（由 `byle_osal.h` 提供，约 200 行）：

| 现 API | byle 映射 | 备注 |
|---|---|---|
| `rtos_init_mutex/lock/unlock` | `os_mutex_create/pend/post` | 无 trylock，必要时用 `os_mutex_pend(...,0)` |
| `rtos_init_semaphore/...` | `os_sem_create/pend/post` | |
| `rtos_init_queue/push/pop` | `os_q_create/post/pend` | |
| `rtos_create_thread` | `os_task_create` | **栈单位 word（bytes/4）**；任务函数禁止 return |
| `rtos_create_psram_thread` | `os_task_create`（内部 RAM） | BR28 无 PSRAM；栈预算见 §6 |
| `rtos_delay_milliseconds` | `os_time_dly(ms/10)` | 10 ms tick |
| `rtos_get_time` | `jiffies_msec()` | |
| `rtos_enter/exit_critical` | `CPU_CRITICAL_ENTER/EXIT` | |

## 5. 分阶段实施与验收

| 阶段 | 内容 | 退出标准 |
|---|---|---|
| **P0 网络底座**（1 天） | `xiaotai_net_port` + `byle_osal` + 单测（主机侧 mock） | 主机测试全绿；fd 预算评审通过 |
| **P1 联网与配网**（2 天） | BLE AA55 配网 + DHCP ready + DNS + GWKA | 实板：配网→IP→`ping`/DNS 解析成功；断网重连 10 次无复位 |
| **P2 平台客户端**（3 天） | 服务发现 + HMAC 鉴权 + 临时 MQTT 绑定 + 永久 MQTT + NTP | 实板：完成一次真实绑定；MQTT 常驻 ≥2 h 无掉线；NTP 误差 <2 s |
| **P3 TiRTC 回归**（1 天） | 用已重建两库跑 `TiRtcStart`/P2P/双向音频 | 与 ESP32/BK7258 设备完成一次双向对讲；无复位 |
| **P4 音频/产品**（3-5 天） | 百里 audio_way 采集播放 + headless UI + 单键 | 回环延迟 <150 ms；AI 对话 + H5 对讲 + 呼叫可用 |
| **P5 三线并发**（1 天） | 对讲 + MQTT + 周期 HTTP 同时跑 | ≥2 h 零复位，fd 峰值 ≤10，无 pbuf 耗尽 |

## 6. 风险与未决项

| # | 风险 | 证据/概率 | 缓解 |
|---|---|---|---|
| B1 | **RAM 不够**：lwip 静态池 ~147 KB + TiRTC 两个 32 KB `rtc_thread` + xiaotai 控制/网络任务 | 中（BR28 链接脚本 RAM0 ≈ 0x9FB80 ≈ 650 KB，但无 PSRAM 兜底） | 音频不用独立 40 KB Opus 栈；TiRTC 用 share 模式复用连接线程（`tgtrp.c` 的 `conn_rt_thread`）；实测 `rtos_get_free_heap_size` 高水位后再定栈 |
| B2 | 双 bank 代码余量 ~110 KB（2712 KB 窗口 / 当前 2.66 MB 固件） | 中高 | xiaotai 侧只带必要模块；评估裁百里 AI 客户端；必要时关双 bank |
| B3 | `SO_RCVTIMEO` int 语义被漏改 | 中（隐蔽） | §3.1 单点封装 + 代码评审 grep `SO_RCVTIMEO` |
| B4 | 单键交互与既有 `headless-key` 三键语义冲突 | 高 | 明确按键映射（短/双/长），产品文档单独写"byle 单键"变体 |
| B5 | mbedtls 预编译库内部 `sock_select` 若被 HTTPS 触发 | 低（当前无 HTTPS） | 保持全链路 `http://`；若上 HTTPS，先在实板压测 |
| B6 | 百里 `syscfg` 掉电安全与 xiaotai 凭证写入语义不一致 | 中 | P1 阶段做断电 100 次写入测试 |
| B7 | BLE 配网与 xiaotai "绑定"是两件事（配网≠绑定） | 中 | 产品流程：BLE 配网 → 联网 → 语音验证码绑定，文案分开 |

**待确认（需产品/上游拍板）**

1. byle 是否保留百里自己的 KWS/AI 对话（与 xiaotai AI 二选一或共存）？
2. 单键长按用于 PTT 还是进配网？（当前建议：短按 primary、双击快捷呼叫、
   长按 PTT；配网用语音指令触发，避免与 PTT 冲突）
3. 服务端能否为 byle 提供固定 IP 或延长 DNS 超时，规避配网后首次解析失败？
4. `xiaotai.chat` 绑定页面是否需要新增"百里设备"型号标识？

## 7. 与 `byle-br28-port-plan.md` 的差异修订

| 计划稿原文 | 本调研结论 |
|---|---|
| D1-D8 待确认 | **全部填实**：pi32v2 clang 4.0.1；uC/OS-II；BSD socket；mbedtls 2.26.1 provider（仅算法）；codec/AEC 外部；SDK 自建线程（32 KB/线程） |
| "TiRTC 需要 BSD socket 语义完整（R1）" | 已验证：20 TCP/16 UDP/55 fd，够用 |
| "新增 `xiaotai_network.c` 注入 sock_api" | 改为 **BSD socket + `xiaotai_net_port`**，不用 sock_api |
| "阶段 2 音频回环 <150 ms" | 保留；但 Opus 栈从 xiaotai 线程移到百里 audio 任务，指标需重测 |
| 未提配网差异 | **新增**：byle 用 BLE AA55，不是 AP 门户；`headless-key` 文案需改 |
