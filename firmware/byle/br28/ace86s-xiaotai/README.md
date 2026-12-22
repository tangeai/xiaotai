# ACE86S 固件入口

[开发板指南](../../../../docs/boards/ace86s-baseboard-v3/README.md)包含首次使用和测试步骤。
请先按[构建说明](../../../../third_party/README.md)准备百里官方 SDK 副本，然后在仓库根目录运行
`python -B tools/build.py --board ace86s-baseboard-v3`。

`tools/build.sh` 负责注入版本与构建标识，执行两次预构建以更新 KWS 资源 CRC，再链接 `out.bin`。
`build/` 下的计数器、临时库、日志和回执仅供本机使用。离线打包需另行执行。
