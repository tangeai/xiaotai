# USB 控制台链接探针

仅用于编译和链接。探针使用默认分区表，切勿烧录到产品板。

激活 ESP-IDF 6.1.1 后，在每个目标各自的临时仓库副本中运行以下命令。每次替换 `chip`，避免跨芯片复用 sdkconfig、组件锁和托管依赖。

```sh
chip=esp32s31
project=port/esp-idf/tests/console_target
build=$(mktemp -d)
idf.py --preview -C "$project" -B "$build" -DIDF_TARGET="$chip" build
python3 "$project/verify.py" "$build"
```

- `esp32s31`、`esp32s3`、`esp32p4` 显式启用 `XIAOTAI_PORT_USB_CDC`。仅 S31 包含进入 ROM 下载模式的硬件操作，其他目标忽略下载请求，仍响应正常复位。
- `esp32c3` 使用 USB Serial/JTAG，不安装 TinyUSB。脚本核对编译数据库、map 和 ELF 定义。
- 主机回归运行 `python3 tools/run_3_0_host_tests.py -R '^port_console'`。

后续切换生产工程时，由工程单独锁定 esp_tinyusb，开启 CDC 与 VFS，移除旧安装入口，在应用首批日志和其他任务打开文件之前调用一次 `xiaotai_console_open(NULL)`。标准流沿用启动时的 0、1、2 号描述符。控制台全程由同一后端持有，设备拔出仅清除线控预备状态。
