# 实时业务运行时

生产实现和私有头放在 `src/`，主机测试及终端回放放在 `tests/`。公开入口仍为 `core/desk/include/xiaotai/live_business.h`，配置项仍由 `core/desk/Kconfig` 提供。

[共享源文件清单](CMakeLists.txt) 由现有构建目标引入，沿用各目标的编译选项和链接依赖。

- ESP-IDF 和主机通过 `core/desk/CMakeLists.txt` 引入通用源文件，按原有条件加入 OTA 传输实现。
- Beken 的组件生成器使用同一份通用清单。
- Linux 终端和主机本地会话回放额外引入 `xiaotai_live_local_sources`。

从仓库根目录运行 `python3 tools/run_3_0_host_tests.py -R 'desk_|live_|core_ui|companion_ui'` 可复查相关测试。测试名称沿用原有前缀。
