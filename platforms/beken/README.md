# Beken 公共平台

Beken 与 ESP-IDF 保持独立 SDK 工程。AP/CP 镜像、工具链、分区、RTOS、媒体驱动、
TLS ABI 和 TiRTC 静态库都由 Beken 平台管理。

- `runtime/`：两块 BK7258 板共用的会话、配网、平台协议、TiRTC 生命周期和音视频实现。
- `src/`：公共板级接口适配；包括音频生命周期、无屏呈现和按键采样。
- `third_party/tirtc/`：匹配当前 AVDK SMP 的库、头文件及来源校验信息。
- `tools/`：公共原生构建、版本身份、SDK 补丁；接受所选工程路径，不隐式选择立创板。

`boards/<vendor>/bk7258` 各自管理 v2 声明式板卡清单。
`lckfb-bk7258` 与 `mgkfb-bk7258` 均已迁入 3.0 共享工程 `firmware/beken/app/`，
通过 `tools/build.py --board <板卡 ID> --product products/companion/product.json` 选择。
单板硬件差异（单屏触摸 vs 双圆眼无触摸、多按键与功放接线）均由各自 `board.json` 声明生成。

通用逻辑从原立创工程迁入本目录，不改变默认立创行为。新板能力限制由其工程显式定义。
主机回归和完整编译只验证软件接入，板级电平、收放/AEC、摄像头和网络业务仍需实板记录。
