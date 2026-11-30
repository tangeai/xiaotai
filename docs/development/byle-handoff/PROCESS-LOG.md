# 过程记录

记录实际实施顺序、遇到的问题和修复方式，供后续排查时对照。日期为 2026-11-29/30。

## 1. 调研阶段

- 读 `byle-port-handoff.md`、`byle-br28-port-plan.md`，确认 TiRTC 的 BR28 库已
  重建、`select` 已由 `byle_select_shim` 改道。
- 盘点 xiaotai 网络使用：只有 `xiaotai_network.c` 和
  `xiaotai_platform_client.c` 直接写 socket；无 `select/poll`。
- 确认杰理 lwIP 的语义差异：
  - `LWIP_SO_SNDRCVTIMEO_NONSTANDARD=1`，超时是 int 毫秒（IR 实证）。
  - `SO_CONTIMEO` 未实现，阻塞 connect 可能等几十秒。
  - `select_cb_list` 丢锁，禁止 select/poll。
  - MTU 1240/MSS 1200，netconn 上限 55。
- 确认 SDK 的 `wifi_enter_ap_mode`/`wifi_scan_req`/`wifi_enter_smp_cfg_mode`
  都是空桩，只有 `lnWIFI_ble_net_mode` 可用。
- 确认 xiaotai 的唤醒只在 ESP 平台（tflite），Beken 无唤醒；按用户决定复用
  ACE86S KWS。

产出：`byle-lwip-network-port.md`、`byle-br28-port-plan.md`。

## 2. 环境与最小固件

1. 建 `C:\xiaotai-src` → 仓库的 junction（中文路径规避）；SDK 内
   `apps/bylesdk/xiaotai_app` → `C:\xiaotai-src`。
2. 在 SDK 的 4 个生成器/配置文件中插入 `XIAOTAI-APP` include 块。
3. 关 `BYLE_AI_EN`、`BYLE_APP_ENABLE`，保留 `BYLE_KWS_ASR_EN`。
4. 加 `app/boot.c` 与 `app/*.inc`，首次 `make` 失败：
   - `XIAOTAI_BOARD_ID` 未定义 → boot.c 增加 `#include "app_config.h"`。
   - `Fifo.o`/`loopbuffer.o` 重复定义 → 移除 SDK 里旧的 `xiaotai_tirtc` 挂载。
   - 移除旧挂载后留下悬空 `LFLAGS += \` → 修正 `include_lib.c` 的续行。
   - `tirtc_probe_task_create` 未定义 → boot.c 提供 no-op。
5. 得到第一个可启动壳固件（双 bank 1600 K）。

## 3. 兼容层与基础设施

1. `byle_osal`：Beken `rtos_*` 映射到 uC/OS-II。
   - 线程栈单位是 word，传 `bytes/4`。
   - `timeout=0` 在 Beken 是“不等待”，uC/OS 是“永久等”，改用
     `os_*_pend(...,1)`。
   - `os_sem_accept`/`os_mutex_accept` 在链接时不存在 → 同样改 `pend(...,1)`。
2. `byle_compat.h`：`beken_mutex_t`/`beken_semaphore_t` 在 Beken 是指针，
   改成指针并在 OSAL 里动态分配 `OS_MUTEX`/`OS_SEM`。
3. `cpu.h` 的 `typedef unsigned char u8, bool, BOOL;` 与 `<stdbool.h>` 冲突：
   改为 `u8, BOOL` + `#ifndef bool` 保护。
4. 工具链 `stdatomic.h` 引用缺失的 `int_least*_t`：在 compat 提供标量原子实现，
   用 `__atomic_*` builtin。
5. storage 从 EasyFlash 改 syscfg：VM 41..44，保留 magic/version/CRC；
   C11 原子门改为临界区。
6. `ETIMEDOUT` 在编译单元里不可见 → 本地定义 `XIAOTAI_ETIMEDOUT 110`。
7. NTP 的 `struct timeval` → `time_t` + `xiaotai_time_set_unix`。

## 4. 网络

1. `xiaotai_net_port.c`：int-ms 超时、非阻塞 connect + SO_ERROR 探测、
   MSG_PEEK 单 fd 可读、DNS、IP。
2. 发现 `wifi_set_event_callback` 也是空桩：SDK 真正的 Wi-Fi 回调在
   `wifi_connect.c` 内部注册，DHCP 后调 `Init_LwIP`。
   → 改为轮询 `netif_default` 是否有 IPv4 地址，不再依赖回调。
3. 启动顺序：`late_initcall` 早于 SDK 的 Wi-Fi 初始化。
   → boot 任务先等 `wifi_is_on()`（有界 5 s）+ 1 s 稳定，再启动产品。
4. BLE 配网成功后用 `wifi_get_mode_stored_info/cur_info` 取 SSID/密码写 syscfg，
   然后 `cpu_reset()`，保持“配网后重启”的既有产品流程。
5. 断线重连：轮询 netif 失联后 `wifi_enter_sta_mode` 重试。

## 5. HTTP/MQTT/绑定

1. 自研 `xiaotai_http.c` 实现 Beken `webclient_*` 子集：
   - GET/POST、空 POST、Content-Length、chunked、TTS 流式读。
   - 补 `webclient_header_fields_get`（Content-Type/Transfer-Encoding）。
2. MQTT 仍用自研实现；`send_all` 对 EAGAIN 重试，`recv=0` 视为 EOF。
3. 绑定全流程照搬 Beken：NTP→发现→report→临时 MQTT→验证码→TTS→
   auth_grant→ACK→落盘。
4. 无 PSRAM：TTS 上限 320 KB→96 KB，TiRTC 发送缓冲 128 KB→32 KB，
   `max_connections` 4→2。

## 6. 音频

1. `xiaotai_onboard_audio.c`：ADC MIC_0 差分 + DAC H1；ADC 回调写环形缓冲，
   `read_pcm` 轮询；提示音走 `audio_way_output_write`。
2. G711 用标准 A-law 算法；与 Python `audioop` 逐值对比 0 处不一致。
3. Opus 直接用 SDK 的 `apps/bylesdk/audio_app/lib_opus_byle.a`（标准 API）。
   SDK 同时链接的 `opus_enc_lib.a`/`opus_dec_lib.a` 会造成重复定义，
   → 从 SDK 链接行移除。
4. Beken AEC API 与百里 `aec_init` 同名冲突 → 宏改名 `xt_aec_*`；
   当前 `xt_aec_proc` 是直通实现，接口/参考环已保留。
5. NS/AGC 改为直通/统计桩，避免引入不匹配的 Beken 算法库。

## 7. 产品层与唤醒

1. 复制 `xiaotai_app.c`、TiRTC 两文件、产品层 9 个模块。
2. 缺 `xiaotai_ui_hit_test.c` 的 action API → 复制该纯几何文件。
3. `_malloc_r` 未解析（TiRTC 的 `strndup`）→ 新增 newlib 重入分配 weak shim。
4. KWS 唤醒：注册 `kws_event_handler_register`，只处理唤醒索引；
   停 KWS→`xiaotai_app_request_ai_start`；会话结束轮询恢复 KWS。
5. 按键/LED 无原理图 → `xiaotai_board_io.c` 明确 TODO 桩（键恒 released）。
6. console/metrics 用桩先保证链接，命令与 heap/RSSI 留 TODO。

## 8. 构建与验证

- 全量 `make -j4` 通过；首版 `make clean` 后重建得到相同 SHA-256，可复现。
- 首版固件：2,651,872 B，双 bank 2696 K / 2712 K。
- `test_byle_board.py` 7/7、`test_board_registry.py` 10/10；
  布局测试仅剩 Windows 上 `bash` 解析到 WSL 的既有环境失败。
- ELF 内确认 `XIAOTAI`、`xiaotai_net`、`wake ignored` 等字符串。
- 未烧录：所有实板行为待现场验证（见 `FLASH_AND_VERIFY.md`）。

## 9. 配网桩依赖修正（2026-11-30）

排查 `wifi_connect.c` 的 AP 能力时发现该文件是**兼容壳**：45 个 API 是空函数
（`{}`），只有 `wifi_on/off`、`wifi_enter_sta_mode`、BLE 配网、休眠、OTA
有实现。其中两个被我们误用：

- `wifi_is_on()` 是空桩 → `boot.c` 的等待循环实际语义未定义。
  改为固定 2 s 稳定期，并打印真实的 `wifi_get_sta_connect_state()`。
- `wifi_get_mode_stored_info()/wifi_get_mode_cur_info()` 是空桩
  → `save_provisioned_credentials()` 永远拿不到 SSID，配网成功后
  `xiaotai_storage_save_wifi()` 必然失败，重启后又会进配网，形成死循环。

修正策略（不改动模块职责）：

1. 模块是 Wi-Fi 配置的唯一持有者；主机不再依赖读取 SSID。
2. 没有本地凭证时，先等 `AUTO_CONNECT_WAIT_MS=8 s` 观察模块自动联网；
   成功就直接进入运行态。
3. 配网拿到链路后，只有**成功写入 syscfg** 才 `cpu_reset()`；否则保持当前
   会话继续绑定，避免“配网→重启→再配网”。
4. 运行时断线：有本地凭证才重发 `wifi_enter_sta_mode`；否则交给模块自重连，
   主机只轮询 netif。

重新构建：2,651,872 B，SHA-256
`70e8ff9edb6aaae2f6c7f3bce46013e97d28208791f854aff7c40f108f6f1ccf`。
仍未烧录；本条修正必须在实板确认「首次配网、重启自动联网、路由器换密码」
三种场景。

## 10. AP 模式结论

官方 SDK **不提供可用的 AP 配网**：

- `wifi_enter_ap_mode()` 等 AP API 在 `wifi_connect.c` 里是空函数。
- BK7238 主机协议（`wifi_driver_bk7238.h` 的 `PKT_*`）没有开 AP 的命令。
- 预编译 `lnwifi.a` 未导出任何 AP 符号。

官方路径是 BLE AA55 配网（`doc/WIFI配网协议.md`），入口
`wifi_enter_pair_mode()` → `set_wifi_ble_net_mode()` → `lnWIFI_ble_net_mode()`。
我们沿用同一路径。

