# 乐鑫 ESP-Mosaico（ESP32-S31）· 3.0 基础版

[返回开发板目录](../README.md)

板卡 ID：`espressif-esp-mosaico-v3`。这是 3.0 基础版的首块硬件样例，**还没有发布固件，也还没有实板记录**；下面的烧录与使用步骤是目标流程，以第一次实板验证的结果为准。

## 烧录

板上唯一的 USB 口接芯片的 USB 2.0 OTG。手动进下载模式：按住 BOOT 再开机。小钛只写应用槽 `main_app`（`ota_0`），出厂系统占用的前 2 MB 不动；写完用看门狗复位回到应用：

```sh
esptool.py --chip esp32s31 --after watchdog-reset write-flash @flash_args
```

不要整片擦除：会抹掉板子出厂带的系统。

## 首次使用

开机后屏幕亮起，按 Function 键或点屏幕开始；配网与 AI 对话的步骤随第一次实板验证补全。

## 规格

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-S31，16 MB Flash，16 MB 八线 PSRAM |
| 屏幕 | 480×480 AMOLED（CO5300，QSPI） |
| 触摸 | CST9217（核心板 V1.0）或 CST9220（V1.2） |
| 按键 | Function（主按键）、POWER、BOOT |
| 网络 | Wi-Fi |
| 级别 | T2 |

## 音视频参数

ES8311 编解码器，16 kHz。采集双声道：第一路麦克风，第二路回采播放声音，给回声消除用。没有摄像头。

## 环境与依赖

只支持 ESP-IDF 6.1（只有 6.1 认识 `esp32s31`）。端口的 ESP-IDF 实现必须带上 `cache_arbiter.c`。TiRTC SDK 只从官网发布页取包并核对哈希，不进仓库。

## 原理图与硬件资料

硬件事实见 [`boards/espressif/esp-mosaico-v3/board.json`](../../../boards/espressif/esp-mosaico-v3/board.json) 与板级说明；原理图以乐鑫官方发布的 ESP-Mosaico 资料为准。

## 开发

产品选择在 [`products/mosaico-s31-basic/product.json`](../../../products/mosaico-s31-basic/product.json)；工程在 `firmware/esp-idf/esp32s31/mosaico-s31-xiaotai/`，现在是骨架（分区表与板级配置已定）。

## 编译

```sh
idf.py -C firmware/esp-idf/esp32s31/mosaico-s31-xiaotai set-target esp32s31 build
```

3.0 各层作为 ESP-IDF 组件接入后才是完整固件；当前骨架只验证工程能配置。

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/build.py --validate
python3 tools/run_3_0_host_tests.py
```

## 排查

- 烧录后进不了小钛：确认只写了 `main_app`，并用了 `--after watchdog-reset`。
- `set-target esp32s31` 报不认识目标：ESP-IDF 版本不是 6.1。

## 验证状态与已知限制

- 板卡清单 `status` 为 `bring-up`：不进下载页和发布资产。
- 实板：未验证。TODO：第一次实板验证后补串口日志摘要、功能矩阵和固件 SHA-256。
- 编译：骨架未在 ESP-IDF 6.1 上编译过。
- 拼接模块（摄像头等）暂不使用。
