# 嵌入式 Linux 应用入口

本工程把 3.0 的板卡、产品、业务模块、媒体管线和平台实现装配为用户态程序。板卡之间共用启动入口。
原有桌面虚拟设备仍使用自己的工程。首块实物目标见[幸狐 Pico Ultra W 指南](../../docs/boards/rv1106/README.md)。

[共享构建入口](CMakeLists.txt)选择业务、媒体、网络和交互模块，并链接平台目标。
[RV1106 平台目标](../../port/linux/rv1106/target.cmake)只提供 Linux 端口、芯片库与设备配置。
新增 Linux 板卡时，先复用现有入口，再按需增加平台能力和板级描述。

## 从仓库根目录开始

```bash
python3 tools/build.py --validate
python3 tools/build.py --board rv1106 --dry-run
python3 tools/build_linux.py --board boards/luckfox/pico-ultra-w/board.json \
  --product products/smart-terminal/product.json --generate-only
```

生成结果位于 `build/rv1106-smart-terminal/generated/`。完整构建需要已编译的匹配 SDK、官网 TiRTC 解包目录和 Linux 工具。
SDK 路径由 `SDK_ROOT` 和 `TIRTC` 提供。`python3 tools/build.py --board rv1106` 执行标准构建。

## 启动与退出

1. `main.c` 仅把硬件、终端和交互三个提供方交给启动接口。`port/linux/rv1106/program.c` 在访问板端状态前处理参数与运行目录锁。只有设备路径才加载外设共享库。
2. [生命周期管理](../../common/framework/src/runtime.c)按表依次启动。⑤ 使用配置工具生成的板表。② 通过服务和媒体接口接线，③ 在所有者线程处理业务。主循环只负责轮询和退出信号。
3. 可执行文件通过 `tirtcctl` 软链接进入本地控制模式。套接字默认仅允许同一有效用户，应用启动锁拒绝第二个实例。
4. 停止时先撤销输入源并等媒体、连接和异步写入收尾。若超时，进程退出并由守护程序重试，避免释放仍在使用的缓冲区。

`--self-test` 在临时状态目录启动框架和工作线程。`--offline` 必须同时指定绝对路径的 `--state-dir` 和 `--run-dir`。
这两个模式不启动配网、摄像头和云连接。`--check-config` 检查厂商库、网卡、信任库及音频配置，不发起云端注册。`--recover-media` 仅用于停机后恢复本机的媒体占用。重复使用活跃的运行目录会返回 75，安装前的配置预检使用独立的临时目录。

## 复核

[架构与设备接入](../../docs/boards/rv1106/architecture.md) 说明层间依赖、动作、租约及验证项。
`xt_panel_replay` 只用于测试，和发布目标使用同一份 LVGL、字体与页面代码，画面来自内存显示服务。
