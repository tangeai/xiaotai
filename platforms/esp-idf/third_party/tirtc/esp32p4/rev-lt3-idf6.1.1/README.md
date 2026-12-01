<!-- tirtc-package-readme: static-v1 -->
# TiRTC Nano SDK：ESP32-P4 rev < 3.0 / ESP-IDF 6.1.1 Mini

本包适用于使用 ESP-IDF 6.1.1 的 ESP32-P4 rev < 3.0 固件。`lib/libTiRTC.a` 同时包含
TiRTC、TiCloudStorage 和配套 TGTRP KCP 实现。

## 使用前确认

- 芯片：ESP32-P4 rev 0.x/1.x。应用工程必须设置 `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y`，本包按该配置和 `CONFIG_ESP32P4_REV_MIN_100=y` 编译；不要与 rev 3.x 配置混用。
- FreeRTOS：1000 Hz，trace、运行统计和统计格式化关闭。`manifest/build-contract.env` 记录该配置下的 `StaticSemaphore_t`、`StaticTask_t`、`TickType_t` 与 `time_t` 字节数；应用的对应类型须保持一致。

- 工具链：`riscv32-esp-elf-gcc 15.2.0`，Espressif `esp-15.2.0_20251204`，RISC-V ilp32f ABI，Newlib。
- 连接目标：`TiRtcConnect()` 的目标设备及 `TiRtcWhipConnect()` 的目标服务须支持 TiRTC/TGTRP KCP 协议。本包关闭 SCTP 和 DTLS，不能连接仅支持标准 WebRTC 的浏览器实现。
- 服务入口：本包关闭 HTTPS/WSS，`TIRTC_OPT_SERVICE_ENDPOINT` 使用 `http://` 地址；TiCloudStorage 的服务入口也须使用 HTTP。传入 `https://` 会返回 `TIRTC_E_INVALID_PARAMETER`。应用自身其他服务的 TLS 配置按其实际需要保留。
- 调用 `TiRtcStart()` 前等待应用所用网络接口取得 IP（例如 Wi-Fi 的 `IP_EVENT_STA_GOT_IP` 或以太网的 `IP_EVENT_ETH_GOT_IP`），确认默认路由、DNS 和系统时间可用；返回成功后继续等待 `TIRTC_EVENT_SYS_STARTED`。

## 工程集成

将 SDK 放入独立 ESP-IDF 组件：

```text
components/tirtc_sdk/
├── CMakeLists.txt
├── app_tirtc.c
├── include/tirtc/
│   ├── basedef.h
│   ├── tiRTC.h
│   ├── tiRTC_stat.h
│   ├── tgtrp.h
│   └── ticloudstorage.h
└── lib/libTiRTC.a
```

`CMakeLists.txt`：

```cmake
idf_component_register(SRCS "app_tirtc.c" INCLUDE_DIRS "include"
    REQUIRES freertos esp_timer lwip esp_netif esp_http_client mbedtls heap vfs pthread esp_libc)
target_link_libraries(${COMPONENT_LIB} PUBLIC
    "-Wl,--start-group"
    "-Wl,--whole-archive"
    "${CMAKE_CURRENT_LIST_DIR}/lib/libTiRTC.a"
    "-Wl,--no-whole-archive"
    "$<TARGET_FILE:__idf_lwip>"
    "$<TARGET_FILE:__idf_freertos>"
    "$<TARGET_FILE:__idf_esp_timer>"
    "$<TARGET_FILE:__idf_heap>"
    "$<TARGET_FILE:__idf_vfs>"
    "$<TARGET_FILE:__idf_pthread>"
    "$<TARGET_FILE:__idf_esp_libc>"
    "$<TARGET_FILE:__idf_esp_netif>"
    "-Wl,--end-group")
```

这些组件由 ESP-IDF 6.1.1 提供系统、网络、时间和 HTTP 客户端支持。基础密码算法
Mbed TLS 3.2.1 的 AES、DES、SHA1、SHA256、MD5 和 HMAC 已随 `libTiRTC.a` 交付，
其符号使用独立前缀，可与 IDF 的 Mbed TLS 4 并存。保持 whole-archive 和平台依赖链接组，确保 lwIP socket、线程、内存和文件接口能在库之间反复解析；
不要再链接其他平台或版本的 TGTRP、Nano 或旧 Mbed TLS 静态库。

应用使用 `#include <tirtc/tiRTC.h>`，云存储使用
`#include <tirtc/ticloudstorage.h>`。在应用 `sdkconfig.defaults` 中配置：

```text
CONFIG_IDF_TARGET="esp32p4"
CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y
CONFIG_ESP32P4_REV_MIN_100=y
CONFIG_LIBC_NEWLIB=y
CONFIG_FREERTOS_HZ=1000
# CONFIG_FREERTOS_USE_TRACE_FACILITY is not set
# CONFIG_FREERTOS_USE_STATS_FORMATTING_FUNCTIONS is not set
# CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS is not set
```

更换配置后运行 `idf.py fullclean` 和 `idf.py build`；以最终生成的
`build/config/sdkconfig.h` 为准。

## 包内容

- `include/tirtc/`：TiRTC 与 TiCloudStorage 公共头文件。
- `lib/libTiRTC.a`：ESP32-P4 rev < 3.0 静态库，包含 TGTRP 和所需密码算法。
- `manifest/build-info.env`：目标架构、ABI、工具链、平台 SDK、功能和依赖。
- `manifest/build-contract.env`：芯片、libc 和 FreeRTOS 配置基线。

## 常见集成问题

### FreeRTOS 布局或 ABI 不匹配

核对 1000 Hz tick、trace/stats、Newlib 和目标芯片 ABI。

### 链接出现重复 crypto 符号或未解析符号

使用完整同一平台 SDK 和 ESP-IDF 6.1.1，并保持 rev < 3.0 配置；保留示例中的组件依赖和链接选项。
不要混用旧 SDK 的头文件、归档或自行加入旧版 mbedTLS。

### 服务入口或连接协商失败

确认 `TIRTC_OPT_SERVICE_ENDPOINT` 使用 HTTP，目标设备或 WHIP 服务支持
TiRTC/TGTRP KCP；本包不支持 HTTPS、SCTP 和 DTLS。
