# Beken 公共平台资源与工具

Beken 与 ESP-IDF 保持独立 SDK 工程。3.0 BK7258 固件统一由共享工程 `firmware/beken/app/`、
芯片接口 `port/beken/` 与外设适配 `hal/beken/` 构建；本目录保留 Beken 平台所需的预编译库与工具支持：

- `third_party/tirtc/`：匹配当前 AVDK SMP 的 TiRTC 静态库、头文件及来源校验信息（登记于 `net/rtc/sources.json`）。
- `tools/`：SDK 补丁（`tools/patches/`）、环境准备、版本身份、日志分析与稳定性验证脚本。

`boards/<vendor>/bk7258` 各自管理 v2 声明式板卡清单。
`lckfb-bk7258` 与 `mgkfb-bk7258` 均通过共享工程 `firmware/beken/app/` 构建，
使用 `python3 tools/build.py --board <板卡 ID> --product products/companion/product.json` 选择目标板。
单板硬件差异（单屏触摸与双圆眼无触摸、多按键与功放接线）均由各自 `board.json` 声明生成。

主机回归和完整编译只验证软件接入，板级电平、收放/AEC、摄像头和网络业务仍需实板验证。
