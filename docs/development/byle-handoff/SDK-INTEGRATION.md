# SDK 集成约束

你方的 Byle SDK 可能是更新版本；本仓库的 `sdk_patch.py` 与本文中的行号/宏名
只是**我方基线 `e7d78bb` 的参考**。请按语义锚点适配，不要盲目照搬行号。

## 1. 构建模型（必须成立）

Byle SDK 是全局 Makefile 工程，没有 per-app 工程文件：

```
make pre_build
  ├─ clang -E build/genFileList.c  → build/fileList.mk
  ├─ clang -E build/include_dir.c  → build/include_dir.mk
  └─ clang -E build/include_lib.c  → build/include_lib.mk
make -j4
```

因此只需要三件事：

1. **源码能被 SDK 看到**：xiaotai 仓库要出现在 `apps/bylesdk/xiaotai_app`
   （junction、symlink、复制均可；我方用 junction 规避中文路径）。
2. **源/头/库清单被挂上**：在三个生成器里加入 xiaotai 的
   `filelist.inc`/`include_dir.inc`/`include_lib.inc`，或在等价位置维护。
3. **配置开关可见**：`cfg.inc` 定义 `XIAOTAI_APP_EN=1`、`XIAOTAI_HEADLESS=1`、
   `XIAOTAI_BOARD_ID`、`XIAOTAI_FIRMWARE_VERSION`。

## 2. 产品配置（硬约束）

| 宏 | 值 | 原因 |
|---|---|---|
| `BYLE_AI_EN` | 0 | 关闭百里云端 AI |
| `TCFG_JOYINSIDE_API_EN` | 0 | 关闭京东 AI 客户端 |
| `JD_IOT_EN` | 0 | 关闭京东 IoT |
| `TCFG_KWS_AI_WAKEUP_KEYWORD_ENABLE` | 0 | KWS 只唤醒，不执行 SDK 的 AI 动作 |
| `BYLE_APP_ENABLE` | 0 | 关闭手机 App 业务（两处定义都要改） |
| `BYLE_KWS_ASR_EN` | 1 | 保留唤醒引擎 |

如果新 SDK 把开关改名/移到 Kconfig，按语义保持“云端 AI/App 关、KWS 开”。

## 3. 工具链兼容

- **bool 与 stdbool**：SDK 的 `cpu.h` 若仍有
  `typedef unsigned char u8, bool, BOOL;`，需要加 `#ifndef bool` 保护，
  否则包含 `<stdbool.h>` 的源会编译失败。
- **stdatomic**：若工具链 `stdatomic.h` 不可用（缺 `int_least*_t`），
  使用本仓库 `compat_include/stdatomic.h` 的标量实现。
- **newlib 重入分配**：TiRTC 的 `strndup` 会拉 `_malloc_r`；保留
  `xiaotai_newlib_shim.c`。

## 4. 网络约束（不能变）

1. 禁止 `select/poll/lwip_select/lwip_poll`。
2. `SO_RCVTIMEO/SO_SNDTIMEO` 只传 int 毫秒。
3. 一条 socket 一个任务一个阻塞点；fd 上限 55。
4. `getaddrinfo` 失败要重试；DNS 用 `dns_setserver`。
5. 不要替换 SDK 的 Wi-Fi 事件回调；就绪状态从 `netif_default` 的 IPv4 地址判断。

排查锚点：

```bash
grep -rn "wifi_set_event_callback" apps/bylesdk
grep -rn "wifi_is_on\|wifi_get_mode_stored_info\|lnWIFI_ble_net_mode" apps/bylesdk
grep -rn "Init_LwIP\|DHCP_SUCC" apps/bylesdk/net_app
```

若新 SDK 的 `wifi_set_event_callback` 已实现，可把 `xiaotai_network.c` 的
netif 轮询换成事件驱动；轮询版本仍然可用。

## 5. 音频库

- **Opus**：本仓库使用 `apps/bylesdk/audio_app/lib_opus_byle.a` 的标准 API
  （`opus_encoder_create/opus_encode/opus_decode`）。
- 如果 SDK 同时链接 `cpu/br28/liba/opus_enc_lib.a` / `opus_dec_lib.a`
  （杰理文件 IO 版），会出现重复定义；需要去掉其中一个。
- **AEC**：SDK 的 `aec_init/aec_fill_*` 与本仓库 `modules/aec.h` 的 Beken API
  同名；我们通过宏改名为 `xt_aec_*` 避免冲突。换库时保留这层改名。
- **Opus/AEC 路径**：`xiaotai_onboard_audio.c`、`xiaotai_audio.c`、
  `xiaotai_aec_byle.c`。

排查锚点：

```bash
grep -rn "get_opus_stenc_ops\|opus_encoder_create\|lib_opus_byle" apps cpu
grep -rn "liba/opus_enc_lib\|liba/opus_dec_lib" build
grep -rn "aec_init" include_lib apps | head
```

## 6. TiRTC 预编译库

本仓库带：

```
platforms/byle/third_party/tirtc/lib/
├── libTiRTC_comb.a      # 已内嵌 plat_byle/net_basic/byle_select_shim
├── libwebrtc_nosctp.a
├── Fifo.o, loopbuffer.o, my_allocator.o
```

若你方重新构建 TiRTC，需保证：

- 导入表无 `lwip_select`/`lwip_poll`，有 `byle_select_shim` 或等价安全等待。
- OSAL 使用本 SDK 的 `os_*`（本包已内嵌 `plat_byle`）。
- 不要把 `Fifo.o`/`loopbuffer.o`/`my_allocator.o` 与其它库重复链接。

## 7. 我方补丁脚本的定位

`firmware/byle/br28/ace86s-xiaotai/tools/sdk_patch.py` 是**参考实现**：

- `--check` 按语义检查 4 个 include 块、旧探针挂载、bool 兼容、
  Opus 文件 IO 库、产品配置开关。
- 新 SDK 的锚点变化时，改脚本里的字符串即可；不要为了通过检查去改 SDK 结构。
- 所有被改文件都有 `.bak-xiaotai` 备份。

如果新 SDK 已经自带等价能力（例如 per-app 工程、KWS 事件回调、标准 Opus），
优先用 SDK 原生机制，保留本仓库的接口层不变。

## 8. 构建验收

```bash
python tools/sdk_patch.py --sdk <sdk> --check
cd <sdk> && make pre_build && make -j4
```

期望：

- `build/fileList.mk` 包含 `apps/bylesdk/xiaotai_app/...` 的源。
- `build/include_lib.mk` 包含 TiRTC 两库与 `lib_opus_byle.a`。
- 产出 `.fw`；大小与双 bank 窗口见基线。
- 板卡测试：`python tools/tests/test_byle_board.py`。
