# 嵌入式 Linux 端口

本目录提供 3.0 的进程、线程、时钟、文件存储和网络实现。产品模块由[共享 Linux 工程](../../firmware/linux/README.md)选择，桌面虚拟设备仍走原有入口。

| 开发板 | SDK 和工具链 | 构建与安装 |
|---|---|---|
| [幸狐 Pico Ultra W](../../boards/luckfox/pico-ultra-w/README.md) | [RV1106 官方下载、版本、SHA-256 和环境搭建](rv1106/README.md) | [从源码编译](../../docs/boards/luckfox-pico-ultra-w/README.md) · [烧录与安装](../../boards/luckfox/pico-ultra-w/flash.md) |

## 移植边界

- `port/include` 提供[芯片接口](../../docs/framework/chip-interface.md)。可选接口列在 [port/contract.json](../contract.json) 的 `optional_interfaces`，不会加入其他平台的必需符号。
- 采集和播放共享设备时钟，各自独占通道。HAL 借出一块音频或一帧图像后先归还，再借下一块。播放和显示提交后回收作业。尚有借用时关闭返回 `BUSY`，归还后重试。
- `rv1106/` 持有芯片驱动、SDK 调用与设备权限管理。平台读取构建生成的板级参数，不解析产品业务配置。私有命令通道仅限同一用户访问。

在仓库根目录执行 `python3 tools/tests/test_rv1106_contracts.py` 检查公开头和媒体格式。依赖及完整回归命令见[开发板指南](../../docs/boards/luckfox-pico-ultra-w/README.md)。
