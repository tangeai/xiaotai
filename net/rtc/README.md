# net/rtc/ · TiRTC 隔离与官网包来源

TiRTC SDK 一律从官网下载，原样使用：不改、不私下重新打包、仓库里不放任何 TiRTC 库文件。

| 文件 | 作用 |
|---|---|
| `sources.json` | 官网包来源清单：每个包的版本、芯片、系统、工具链、在官网发布站上的路径、SHA-256；官网还没有包的芯片写在 `missing` 里 |
| `include/xiaotai/net_rtc.h` | 查询本次构建链接的是哪个官网包；TiRTC 头文件只出现在本目录 |
| `host/rtc_stub.c` | 没有 TiRTC 的构建（主机、官网暂无包的芯片）用的桩，如实返回 `XIAOTAI_ERR_NOT_SUPPORTED` |

工具：`tools/tirtc_sources.py`。

```bash
python3 tools/tirtc_sources.py check                         # 清单规则，且 net/rtc/ 里没有二进制
python3 tools/tirtc_sources.py find esp32s3 6.0.3            # 某芯片和 ESP-IDF 版本对应的官网包
python3 tools/tirtc_sources.py fetch esp32s3-idf6.0          # 下载到 git 忽略的 tirtc-sdk/ 并校验哈希
python3 tools/tirtc_sources.py verify esp32s3-idf6.0 包.tgz  # 自己下载的包核对哈希
```

规则：

- 只收官网发布站上的包，地址是 `sources.json` 的 `release` 加包路径；不收本地自编、他人转发的包。
- 哈希不一致就不用，下载工具会删掉这次下载。
- 需要改 SDK 时，以开发者身份向 SDK 发布方提需求，等官网发布新版本后再改清单。

## 现状

- 官网包：ESP32-S3、ESP32-P4 的 TiRTC 2.6.3（ESP-IDF 6.0.3、5.5.x 两条线）。
- 缺口：ESP32-S31（ESP-IDF 6.1）官网还没有 TiRTC 包，需要 SDK 发布方在官网发布；在此之前 S31 只能编出不含 TiRTC 的构建。
