# CoreS3-Lite ESP-IDF 工程

当前使用 **ESP-IDF v6.1.1**（`051e4c4eb20346e043cdd47bc388fde75ff8af63`）和 TiRTC SDK 2.6.3。
从仓库根目录激活 `. tools/activate_esp_idf.sh`，运行 `idf.py --version` 核对。

```bash
python3 tools/build.py --board m5stack-cores3-lite --variant ili9342c
```

仅支持 ILI9342C，默认构建与显式变体一致。输出在本工程 `build/`；首次使用、烧录、参考来源和
实板待验证项见[开发板指南](../../../../docs/boards/m5stack-cores3-lite/README.md)。

## 正式 Lua rev.6 检查点候选

在对应候选提交的干净检出中执行以下命令。构建身份取自该提交固定的
`BUILD_NUMBER`，输出在此工程的 `build/`。

```bash
. tools/activate_esp_idf.sh
cd firmware/esp-idf/esp32s3/m5stack-cores3-lite
idf.py -DSDKCONFIG=build/sdkconfig \
  '-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.checkpoint.defaults' \
  -DXIAOTAI_BOARD_VARIANT=ili9342c build
```

使用空的 `build/` 生成配置。检查点配置显式启用两角色 Lua，关闭显示对照与
MicroPython，启用 ESP-IDF 可复现构建选项。常规配置仍按本页开头命令选择。
