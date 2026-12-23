# 更换百里 TiRTC 预编译包

日常构建直接使用仓库中的库和头文件，按[构建说明](README.md)操作即可。
升级时从 TiRTC 发布渠道获取适用于 JL701N、pi32v2-r3、µC/OS-II 的 mini 包。

1. 核对包来源、版本、SHA-256、工具链、厂商 SDK 提交、ABI 和传输能力。
2. 从同一包提取 `lib/libTiRTC.a` 及 `include/tirtc/` 中的三个在用头文件到
   `platforms/byle/third_party/tirtc/` 对应位置。保留文件原始字节。
3. 同步更新[版本清单](tirtc.release.pin)、[二进制清单](BINARIES.md)、
   [构建信息](manifest/build-info.env)和[第三方声明](TIRTC-NOTICES.md)。
   顶层 `version` 对应 `tiRTC.h` 的公开接口版本，`[artifact]` 下的 `version` 对应原包的
   `SDK_VERSION`。只登记可核实的源码提交，移除上一个包的来源记录。
4. 在仓库根目录执行 `python -B third_party/tools/check_tirtc_release.py`，确保
   工具链的 `llvm-nm` 在 PATH 中。核对库、公开头与符号契约。
5. 在独立的百里 SDK 副本上按[构建说明](README.md)验证补丁、编译并离线打包。
   记录构建号、源码提交、链接回执和固件 SHA-256。
6. 在 ACE86S 上确认启动标识，回归微信单讲、双讲、长通话、AI 对话和会话切换。
   分开记录构建与实板结果。
