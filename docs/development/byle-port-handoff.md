# 小钛 × 百里 ACE86S 适配——新会话开工档案

> 给适配会话的完整上下文（2026-11-29）。本文档由主调试会话整理，
> 适配工作请在新会话中独立进行，避免上下文污染。

## 0. 你（适配会话）需要知道的一切

### 0.1 任务

把小钛（xiaotai，本仓库）适配到百里 ACE86S 开发板（BR28 内核），
目标：H5 网页对讲 + AI 语音，跑在 ACE86S 模组 + 底板 V3 上。

### 0.2 适配计划（已成稿，直接执行）

**读这个文件**：`docs/development/byle-br28-port-plan.md`
- §2 百里 SDK 可复用组件清单（网络/TLS/codec/AEC 全有——用百里的，享受 pi32v2 优化）
- §3 TiRTC 依赖占位表 **D1-D8 已全部填实**（见攻坚记录 §5）
- §4 目标目录结构（platforms/byle/ + boards/byle/ + firmware/byle/）
- §5 OSAL 映射表（FreeRTOS → uC/OS-II，预计 ≤400 行）
- §6 六阶段路线（每阶段有退出标准）
- §7 风险登记（R1-R7，全部有实测数据）

### 0.3 百里侧已验证能力（不用再踩的坑）

**基线文档**：`F:\探鸽\ACE86S-从开箱到AI对话-全流程记录.md`
- 编译环境：junction `C:\byle → F:\byle`，`make clean && make pre_build && make -j4`
- 硬件全链路验证过：MIC（差分模拟咪）/SPK/KWS/BLE 配网/云端 AI 对话
- 日志：**UART PA6 @1M（COM12/CP2102，可靠）** + CDC COM13（时好时坏）
  - ⚠️ CDC 三种死法（真复位/USB 抖动/管道僵死）——优先用 UART
- 配网：语音"进入配网模式"→ nRF Connect 连 byle_app → 0xa040 写 0x3001 帧（AA55 协议）
- 烧录：byle_bootloader（管理员）→ BR28 UBOOT USB Device → GUI 升级工具

### 0.4 TiRTC 现状（⚠️ 关键！不是零起步）

**攻坚记录**：`F:\探鸽\TiRTC-根因攻坚全记录.md`
- TiRTC 试用包已集成进固件并验证：**TiRtcInit/Uninit/Start 全部 PASS**
- **已修复一个致命 bug**：杰理 lwip 的 select() 无声硬故障（select_cb_list 丢锁，
  IR 定案见攻坚记录 §10.6）——**修复已 100% 收进 TgSysAdpt（提交 `cd9c80e`）**：
  byle.mak 注入 `-Dlwip_select=byle_select_shim` 全树编译期改道 + `byle_select_shim.c`
  安全替身（读=MSG_PEEK 探针/写=SO_ERROR/异常=忽略）。
  **tgwebrtc / tirtc-nano 源码零改动**（tgwebrtc 与上游 HEAD 逐字节一致，git status 干净）
- 部署两库已重建并 nm 验证：`lwip_select` 未定义导入 = 0（两库）
- TiRTC 源码三件套在 `F:\探鸽\pack\pack\`（junction `C:\tirtc-src`），
  三项目源码重建全部打通（ARCH=byle）
- ⚠️ **当前 504a 固件跑的是旧库**（SA_socket_poll_read 接缝版，功能等价）；
  新库（cd9c80e）**尚未设备回归**——下次烧录后先过一遍
  TiRtcStart / P2P 会话 / 双向音频，再视为已验证
- **当前固件 a9ef/242f/504a 已含 TiRTC**（会话待命状态），与百里 AI 栈共存验证通过

### 0.5 TiRTC 测试环境凭据（gitignored，本地文件）

`apps/bylesdk/xiaotai_tirtc/tirtc_test_credentials.h`：
- endpoint: `http://ep-test-tirtc.tange365.com`
- device_id: `TIP48C5XDRQF` / secret: 见文件
- （会话测试服务可达、鉴权 OK——曾验证）

### 0.6 小钛侧关键接口（适配的对接面）

| 小钛接口 | 位置 | 适配方向 |
|---|---|---|
| `xiaotai_board_audio_adapter_t` | `platforms/common/include/xiaotai_board_audio.h` | 写 byle 版：read_pcm→ADC MIC_0 / write_pcm→DAC H1 |
| TiRTC 生命周期封装 | `platforms/beken/runtime/include/xiaotai_tirtc.h` | **照抄接口**，实现换成 uC/OS 版 |
| 平台结构范本 | `platforms/beken/`（README+runtime+src+third_party+tools）| 完整参照 |
| 板卡登记 schema | `boards/schema/board.schema.json` | platform/target 枚举 + "byle"/"br28" |
| 网络会话 | TiRTC WHIP（`TiRtcConnect` / `on_audio` 回调）| TiRTC.h 已有完整 API |

## 1. 建议的开工顺序（阶段 1-3）

```
阶段 1（半天）：目录骨架
  - boards/schema/board.schema.json: platform 枚举 + "byle"、target + "br28"
  - boards/byle/ace86s-baseboard-v3/board.json（对照 lckfb 的 bk7258 版）
  - platforms/byle/ 骨架（README/runtime/src/third_party/tirtc/tools）
  - third_party/tirtc/: 从 F:\探鸽\byle-tirtc\ 拷 include/lib/manifest
    （⚠️ 用我们重建的干净版 .a——F:\tangework\...\xiaotai_tirtc\lib\ 里的两个 .a
      已含 select 绕过与 diag 插桩；diag 可留可删）
  - firmware/byle/br28/ace86s-xiaotai/: 挂进百里 build（genFileList.c/
    include_lib.c/include_dir.c 三生成器——参照 xiaotai_tirtc 的既有挂法）

阶段 2（1-2 天）：音频环
  - platforms/byle/src/xiaotai_onboard_audio.c 实现 adapter：
    read_pcm → ADC MIC_0 差分（16k/16bit/mono）
    write_pcm → DAC H1 输出（音量走 byle 的 user_set_app_audio_volume）
    set_muted → MUTE 脚（PG0，LOW_MUTE）
  - 退出标准：本机回环测试（录音→播放）延迟 <150ms

阶段 3（2-3 天）：TiRTC 音频对讲
  - platforms/byle/runtime/src/xiaotai_tirtc.c：对照 beken 版生命周期封装
  - 音频链：ADC → 百里 AEC（ANS_MODE_AEC_ENHANCE，CONFIG_AEC_M=256 硬件辅助）
    → Opus（lib_opus.a）→ TiRtcSendAudioStream
  - 接收：on_audio → Opus dec → DAC
  - 退出标准：与 ESP32/BK7258 设备完成一次真实双向对讲
```

## 2. 已知坑（适配期会再遇到，提前预警）

| # | 坑 | 对策 |
|---|---|---|
| 1 | **中文路径必死**：Win32 make + llvm-ar 在 `F:\探鸽` 下 GBK/UTF-8 混乱 | 已建 junction `C:\tirtc-src → F:\探鸽\pack\pack`；源码树操作一律走 junction |
| 2 | **改 .a 不重链**：make 不追踪 .a 依赖 | `rm byletools/out.bin` 强制重链 |
| 3 | **改 tool_*.h 必须 pre_build**：否则 fileList.mk 不更新 → undefined reference | `make clean && make pre_build && make -j4` |
| 4 | **byle_kws_lib.h 会被 pre_build 覆盖** | 已 attrib +R 只读；升级 SDK 时复查补丁 |
| 5 | **任务函数禁止 return**（杰理 OS） | 任务跑完 `while(1) os_time_dly()` 停放 |
| 6 | **lwip_select 无声硬故障**（已定案，攻坚记录 §10.6：杰理分叉丢掉了 select_cb_list 三处锁保护 + seqlock 计数器；多 socket/高频事件下，TCPIP 线程无锁遍历到已销毁的 select_cb 栈帧 → 野指针 → 复位。fd=4 只是当时观测面，无编号界限） | 一切 socket 等待走 `SA_socket_poll_read`（TgSysAdpt），**任何代码不得直接调 lwip_select** |
| 7 | **GWKA 间隔 bug**：当前 2.5s（应 25s） | `gw_keepalive.c` 的 `GWKA_PERIOD_S * 10` 改 `* 100` |
| 8 | **log 中文乱码**：GBK（设备）vs UTF-8（终端） | pyserial 读后 `.decode('gbk', errors='replace')` |
| 9 | **串口监视器单实例**：多个 monitor 抢同一 COM → PermissionError | 启动前检查 `Get-CimInstance Win32_Process` |
| 10 | **byle 无 AP 模式**：`wifi_enter_ap_mode` 等 AP 三件套是空壳，BK7238 模组命令集（SET_WIFI/收发包/GET_IP）纯 station 数据面，`lnwifi.a` 无 AP 符号——xiaotai 的 AP+captive portal 配网路线无地基 | 配网映射到 **BLE 路线**（已验证：nRF Connect 连 byle_app → 0xa040 写 0x3001 AA55 帧）；at_device 框架的 SoftAP 属 ESP 类模组产线，与 BK7238 无关 |

## 3. 当前设备状态（交接时快照）

- **固件**：504a（v10 全功能 + TiRTC + select 绕过 + GWKA 心跳（2.5s bug 待修）+ 双路日志）
- **运行**：稳定，TiRTC 会话待命（未 Connect），JoyInside 在线
- **监视**：GWKA verify monitor 跑着（12h 窗口，`F:\探鸽\byle_gwka_monitor.txt`）
  - 中期结论：504a 运行 5:34+ 零断开（基线 5:54 被踢）——网关心跳防踢初步有效
  - ⚠️ GWKA 间隔是 2.5s（tick 算术 bug），量产前改 25s
- **网络**：连接正常（192.168.2.11，网关 192.168.2.1）

## 4. 适配会话的开场白建议

新会话开场直接说：

> 读 F:\探鸽\xiaotai\docs\development\byle-port-handoff.md，
> 按 §1 的阶段 1 开始：先扩展 boards/schema 枚举 + 登记 boards/byle 板卡 +
> 建 platforms/byle 骨架。TiRTC 库用
> F:\tangework\byle_ai_audio_ui_sdk\apps\bylesdk\xiaotai_tirtc\lib\ 里
> 已验证的两个 .a。百里 SDK 在 F:\tangework\byle_ai_audio_ui_sdk。

（其他会话的上下文无需重复——本文档 + 三份参考文档已覆盖全部。）

## 5. 杰理 lwip 约束下的网络适配规则（含 P2P 对讲场景）

> 前提：必须用杰理提供的 lwip（`lwip_2_1_3_byle.a`，链接 map 确认）。
> IR 定案（攻坚记录 §10.5-§10.6）：雷**只有一颗**——select/poll 的
> select_cb_list 等待机制丢锁；其余全部可用。

### 5.1 安全地图（全部实测/IR 验证）

| 用法 | 状态 |
|---|---|
| 多条 socket 并发（send/recv） | ✅ 表 55 项，504a 固件 4-6 fd 并发验证 |
| 阻塞 recv + `SO_RCVTIMEO` | ✅ setsockopt 有 case 4102，杰理自家在用 |
| TCP/UDP 收发、DNS、TLS | ✅ JoyInside 日常在跑 |
| **lwip_select（多 waiter/高频事件）** | ❌ **无声硬故障，禁用** |
| **lwip_poll** | ❌ 与 select 共用 select_cb_list（IR 实锤），禁用 |
| mbedTLS（byle blob） | ✅ 走 `sock_select`（杰理单 fd 封装），安全区 |
| TiRTC（重建库） | ✅ `SA_socket_poll_read` 绕过 |

### 5.2 六条硬规则

1. **等待原语白名单**：只允许 ①阻塞 recv（配 SO_RCVTIMEO）②`SA_socket_poll_read`
   （MSG_PEEK 探针，TiRTC 内部已用）。`lwip_select`/`lwip_poll` 一律禁止。
2. **编译期钉死**：在 platforms/byle 公共头加陷阱——
   `#pragma poison select poll`（或同名宏炸弹）。xiaotai 本体已 grep 确认
   零调用，钉死零代价。
3. **一连接一等待点**：每条 socket 归属一个任务、一个阻塞点。禁止
   "一个线程 select 多 fd"的 POSIX 习惯进入本项目。P2P/ICE 天然满足
   （信令线程 + tgtrp 媒体线程 + MQTT 任务各管各的）。
4. **fd/内存预算**：P2P 通话满配 ≈ MQTT(1)+信令(1)+媒体UDP(1)+TURN(0-1)
   +HTTP瞬时(1)+GWKA(瞬时) ≤ 7 并发，fd 表 55 项无压力；
   阶段 1 需实测 MEMP 池高水位（pbuf/tcp_pcb/netconn）在
   "通话+MQTT+HTTP 并发"下的余量（计划文档 R1 的落实）。
5. **空闲保活三件套**（idle 断开的教训，三个踢除源各管一个）：
   MQTT PINGREQ（xiaotai 已有 0xC0，上 byle 后验证间隔）/
   GWKA 25s（先修 ×10 bug）/ TGTRP 的 STUN keepalive（P2P NAT 绑定，
   验证通话空闲期它在发）。
6. **新网络库准入命令**：链接前
   `llvm-nm -u xxx.a | grep -E "select|poll"`——import 表出现
   `lwip_select/lwip_poll` 即退回，出现 `sock_select`（杰理单 fd 封装）可放行。

### 5.3 阶段 3 退出标准追加

P2P 双向对讲 + MQTT 常驻 + 周期 HTTP 上报三线并发 ≥2h：零复位、
fd 高水位 ≤10、无 PBUF 耗尽日志 → 才算过。

### 5.4 架构决策项：tgwebrtc 零触碰化——**已落地**（2026-11-29 晚，TgSysAdpt 提交 `cd9c80e`）

方案 B 已实现：`Rules/byle.mak` 的 `EXTRA_CFLAGS` 注入 `-Dlwip_select=byle_select_shim`——
lwip 头 sockets.h:651 的 `#define select → lwip_select` 宏递归使
select/lwip_select 两种拼法全部编译期改道。

shim 在 `TgSysAdpt/src/byle_select_shim.c`（读=MSG_PEEK 探针；写=SO_ERROR 特判连接完成 +
乐观可写，sockutil.c:501 的 EWOULDBLOCK 重试循环兜底；异常=忽略），
经 net_basic.c 文本包含进 comb，下游 Makefile 零改动。

爆炸半径
= 三项目源码树的 select 调用；杰理预编译库（mbedtls→sock_select 链）与
百里固件自身代码不受影响。

当前状态：三项目重建 0 error、两库 nm 验证 lwip_select 导入 = 0、
tgwebrtc/tirtc-nano 与上游 HEAD 逐字节一致。

**剩余动作：设备回归**（烧录新库后过 TiRtcStart / P2P 会话 / 双向音频）——
放在 xiaotai 会话阶段 0/1 顺路完成。
