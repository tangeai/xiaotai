# 微雪 ESP32-P4 3.5 寸屏 · 3.0 基础版工程

板：[`boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5`](../../../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/README.md) · 产品：[`products/companion`](../../../../products/companion/product.json)

3.0 各层作为 ESP-IDF 组件接入（[`../../xiaotai_components.cmake`](../../xiaotai_components.cmake) 按 `xiaotai_*` 名登记；这个工程编哪些组件、板包目录在哪，读 `generated/xiaotai_3_0.cmake`，由 `tools/generate_3_0_config.py` 从板清单和产品清单生成，不手写。登记的有 `port/`、`common/framework`、`common/eventlog`、`common/at`、`hal/`、`hal/drivers`、`hal/drivers/hosted`、`hal/drivers/camera`、`net`、`net/discovery`、`net/signaling`、`net/rtc`、`core/identity`、`core/call`、`core/desk`、`app/desk_console`、`app/status_panel`），板包是 `boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5`。和 Windows 样例、ESP32-S31 工程用同一份 L1～L5 源码。

`main/main.c` 只调用各板共用的启动入口 `xiaotai_esp_app_start()`（[`../../common/xiaotai_esp_app`](../../common/xiaotai_esp_app)），没有板级钩子，也没有开机自测。日志和串口命令都走 UART0（板上 USB 转串口，115200）。开机依次做：

1. 启动板表，准备屏、触摸和按键。失败时日志是 `hal live prepare failed: <错误码>`，后面几步都不再做，串口命令也不会启动。
2. 启动框架：身份、网络、业务三个模块，加上屏幕界面和串口控制台。控制台就绪时打印 `interactive console started (active=1)`，之后可用 `AT+HELP` 列出这版固件真有的命令；没有 `AT+HAL`。
3. 网络引擎经 SDIO 接上 ESP32-C6，再联网。没存过 Wi-Fi 时打开配网，网页配网和串口配网都编进来了（`sdkconfig.defaults` 的 `CONFIG_XIAOTAI_NET_PROVISION_PORTAL`、`CONFIG_XIAOTAI_NET_PROVISION_SERIAL`），操作步骤见[板卡说明](../../../../docs/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md#首次使用)。
4. 联网后取服务列表，地址是 `main/Kconfig.projbuild` 的 `XIAOTAI_P4_DISCOVERY_URL`，默认是产品的官方发现地址。没绑定就在屏上显示绑定码；绑定过就对时、登录、保持在线、上报设备档案并同步联系人。

协处理器 SDIO 收发队列各 10 个（`sdkconfig.defaults`）：每个排队的包在内部 RAM 占一块 1536 字节的 DMA 缓冲，10 个把最坏情况压到约 30 KB（2.x 是 20 个，约 60 KB）。

默认不含 TiRTC，能配网、绑定、登录和同步联系人，不能对话和通话。可选的 TiRTC 构建：`python3 tools/tirtc_sources.py fetch esp32p4-idf6.1` 取官方组件仓的 ESP-IDF 6.1 库和头文件到 git 忽略的 `tirtc-sdk/`，再 `idf.py -C firmware/esp-idf/esp32p4/waveshare-p4-xiaotai -B <构建目录> -DXIAOTAI_TIRTC_DIR=<仓库>/tirtc-sdk/esp32p4-idf6.1 build`；配置阶段逐个核对 SHA-256、芯片、ESP-IDF 版本和 ABI 尺寸。这种构建里，AI 对话由按键、屏上按钮或 `AT+AI` 随时发起，对讲房间与设备互呼由 `AT+ROOM`、`AT+CALL` 发起（`sdkconfig.defaults` 把 lwIP 套接字上限提到 16，通话的 P2P 链路在时挂断请求仍有套接字可用）（取 AI 令牌、TiRTC 以 WHIP 连 AI、`start_session`、上行麦克风 PCMA、下行放音与字幕上屏、`end_session` 后释放）。协处理器升级命令开着，用端口的 HTTP 客户端。屏驱动用 Espressif 组件库的 `esp_lcd_st7796`，音频用 `esp_codec_dev`，协处理器链路用 `esp_hosted`，Wi-Fi 调用用 `esp_wifi_remote`，摄像头用 `esp_video`，MQTT 客户端用 `espressif/mqtt`，回声消除用 `espressif/esp-sr` 2.6.1（`esp-dl` 限在 3.3.16 以下）；`esp_h264` 1.4.1 单独钉住（`esp_video` 按条件拉它，全新求解时看不到条件）。版本都在 `main/idf_component.yml`，`dependencies.lock` 记哈希。ESP-Hosted 的 SDIO 引脚和复位脚由板卡清单生成到 `generated/xiaotai_hosted.defaults`；摄像头的传感器型号和输出格式在 `sdkconfig.defaults`。

## 两条硬约束

1. **ESP-IDF 6.1 要带缓存仲裁修正**：6.1 把 P4 共享的 L1 数据缓存仲裁设成会活锁的模式（esp-idf issue 19369），开机可能停在访问异常。端口的 ESP-IDF 实现里 `cache_arbiter.c` 开机改回轮询，链接时用 `-u xiaotai_port_cache_arbiter_link` 保住。
2. **只写应用槽**：`partitions.csv` 与板上已有布局一字不差；`nvs`（设置、Wi-Fi、绑定）在应用槽下面，烧录不擦不写。网络引擎只读 2.x 的 `wifi_cfg`（`import_space`），自己要记的（连上过的网络）只写独立命名空间 `xiaotai_net`，2.x 的键一个字节都不动；2.x 绑定过的设备沿用原来的身份；没绑定的设备完成首次绑定时，新身份会写进 `nvs`。**不要用 `idf.py flash`、`erase-flash` 或 `write-flash @flash_args`**。这次编出的引导程序不烧（只为装进分区表前的 0x6000，把引导程序日志调到 warning）。

## 编译与烧录命令

```sh
idf.py -C firmware/esp-idf/esp32p4/waveshare-p4-xiaotai -B <构建目录> set-target esp32p4
idf.py -C firmware/esp-idf/esp32p4/waveshare-p4-xiaotai -B <构建目录> build
python3 tools/firmware/app_only_flash.py <构建目录> --project firmware/esp-idf/esp32p4/waveshare-p4-xiaotai \
    --port <串口> --protect-below 0x10000 --after hard-reset
```

`app_only_flash.py` 只检查、不烧录：核对编出的分区表与 `partitions.csv` 一致、应用落在 0x10000 起的 `factory` 槽且装得下，然后打印只写应用槽的 esptool 命令。板上 USB 转串口接着 EN 和 BOOT，esptool 自己能进下载模式，不用按键。

首次全量烧录（擦掉 `nvs`、绑定要用新验证码重来）和保留 `nvs` 的开发烧录（只写应用槽）的区别，以及设备指纹为什么擦除前后不变，见[板卡说明](../../../../docs/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md#首次全量烧录与保留-nvs-的开发烧录)。
