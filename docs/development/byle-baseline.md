# 百里 ACE86S 适配基线（2026-11-30）

记录第一次"全量 xiaotai 编译成固件"的构建结果、已落地模块和待实板验证项。
后续任何适配改动都以此文件为回归基线。

## 构建

| 项 | 值 |
|---|---|
| 分支 | `feat/byle-ace86s-port` |
| Byle SDK | `F:\tangework\byle_ai_audio_ui_sdk`（提交 `e7d78bb`） |
| 工具链 | `C:\byle\ByleStudio\pi32\bin`（pi32v2 clang 4.0.1） |
| 源码入口 | `C:\xiaotai-src` → 本仓库；SDK 内 `apps/bylesdk/xiaotai_app` → 仓库根 |
| 构建命令 | `bash firmware/byle/br28/ace86s-xiaotai/tools/build.sh` |
| 产物 | `build/ace86s-xiaotai-0.1.0.fw` |
| 固件大小 | 2,651,872 B |
| 构建号 | 4（`XIAOTAI_BUILD_ID` = `7c99054`） |
| 双 bank 代码窗口 | 2696 K / 2712 K（余量约 108 KB） |
| SHA-256 | `d3d191c8c19ac0b513af9b7ece07f3218b87ec8b5b36e2a166b23198f9dcbd75` |
| 可复现性 | `make clean` 后全量重建得到相同 SHA-256 |

原生构建等价于：

```bash
MSYS_NO_PATHCONV=1 cmd.exe /c "cd /d F:\tangework\byle_ai_audio_ui_sdk && \
  byletools\compiler_tools\make.exe pre_build && \
  byletools\compiler_tools\make.exe -j4"
```

## 已落地

| 模块 | 文件 | 状态 |
|---|---|---|
| 平台骨架 | `platforms/byle/` | 已建 |
| 板卡清单 | `boards/byle/ace86s-baseboard-v3/board.json` | 已登记 |
| 固件工程 | `firmware/byle/br28/ace86s-xiaotai/` | 已接入 |
| SDK 挂载 | `build/{genFileList,include_dir,include_lib}.c` + `src/byle_studio_cfg.h` | 4 处 `XIAOTAI-APP` 块 |
| SDK 兼容补丁 | `include_lib/driver/cpu/br28/asm/cpu.h` 的 `bool` typedef | stdbool 兼容 |
| 旧探针挂载 | `apps/bylesdk/xiaotai_tirtc/*` | 已从 SDK 移除（库改由本仓库提供） |
| OSAL | `byle_osal.c/h` | Beken `rtos_*` → uC/OS-II |
| 兼容层 | `byle_compat.h`、`compat_include/` | Beken 类型/错误码/头路径 |
| 网络底座 | `net/xiaotai_net_port.c` | int-ms 超时、连接超时、单 fd 探测、DNS |
| 配网 | `runtime/src/xiaotai_network.c` | BLE + netif 轮询 + 断线重连 |
| HTTP/MQTT/NTP | `xiaotai_http.c`、`xiaotai_platform_client.c` | 自研 HTTP；MQTT/NTP 已改语义 |
| 音频 | `xiaotai_audio.c`、`xiaotai_onboard_audio.c`、`xiaotai_g711.c` | ADC/DAC adapter、A-law、Opus（标准库 `lib_opus_byle.a`） |
| AEC | `xiaotai_aec_byle.c` | **直通桥接**（接口保留，算法待接） |
| NS/AGC | `xiaotai_audio_ns.c`、`xiaotai_audio_agc.c` | 直通/统计桩 |
| TiRTC | `xiaotai_tirtc.c`、`xiaotai_tirtc_recovery.c` | 生命周期/恢复已编入 |
| 唤醒 | `xiaotai_wake.c` | KWS 唤醒 → `xiaotai_app_request_ai_start` |
| 无屏 UI/按键 | `xiaotai_headless_ui.c`、`xiaotai_key_input.c`、`xiaotai_board_io.c` | 已编入；LED/按键 GPIO 未登记 |
| 产品层 | `product/src/*`（9 个模块） | 已编入 |
| 视频 | `xiaotai_video_stub.c` | 返回 NOT_SUPPORT |

## 待实板验证（用户烧录）

1. 启动：PA6 @1M 日志出现 `[XIAOTAI] ... boot`、`[OSAL] selftest PASS`、`[XIAOTAI] app start rc=0`。
2. BLE 配网：`[NET] state=prov transport=ble` → 手机下发凭证 → `[NET] state=dhcp ip=...` → 重启 → `[NET] state=sta`。
3. 凭证持久化：`syscfg` 的 VM ID 41..44 是否可写；重启后不再进配网。
4. 绑定：`[BIND]` 阶段、验证码 TTS 是否可听。
5. TiRTC：`[TIRT]` 启动/P2P/AI 会话。
6. 音频：ADC/DAC 引脚与增益、AEC 直通是否可接受、Opus 与 H5 互通。
7. 按键/LED：`xiaotai_board_io.c` 目前是 TODO 桩，需按实板 GPIO 补齐。
8. 内存：`rtos_get_free_heap_size()` 当前返回 0（SDK 无返回型 API），需用 `mem_stats()`/日志观察。

## 已知限制

| 限制 | 影响 | 下一步 |
|---|---|---|
| AEC 直通 | 对讲回声未消除 | 接百里 `aec_init/aec_fill_*` |
| NS/AGC 桩 | 无降噪/自动增益 | 接百里 ANS/AGC |
| 按键/LED GPIO 未登记 | 单键与指示灯不可用 | 补底板原理图与 `board_io` |
| console 命令未注册 | 只能看日志 | 接 byle CLI 或 UART 命令 |
| metrics heap=0 | 资源观测受限 | 找 SDK 返回型 heap API |
| 双 bank 余量 ~16 K | 后续加功能会超 | 裁剪资源或评估分区 |
| 无唤醒预录 | 唤醒首字可能丢 | 可选环形缓冲 |

## SDK 改动与回滚

`tools/sdk_patch.py` 可重复执行；所有被改文件都有 `.bak-xiaotai` 备份。回滚：

```bash
cd F:/tangework/byle_ai_audio_ui_sdk
cp build/genFileList.c.bak-xiaotai build/genFileList.c
cp build/include_dir.c.bak-xiaotai build/include_dir.c
cp build/include_lib.c.bak-xiaotai build/include_lib.c
cp src/byle_studio_cfg.h.bak-xiaotai src/byle_studio_cfg.h
cp include_lib/driver/cpu/br28/asm/cpu.h.bak-xiaotai include_lib/driver/cpu/br28/asm/cpu.h
```

注意：`build/include_lib.c` 还包含移除旧 `xiaotai_tirtc` 挂载与 SDK Opus 文件 IO 库的改动；
回滚后需重新执行 `tools/sdk_patch.py` 或手工恢复。
