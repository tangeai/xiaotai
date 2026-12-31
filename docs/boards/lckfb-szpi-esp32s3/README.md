# 立创·实战派 ESP32-S3 · 3.0 共享工程

<a id="立创实战派-esp32-s3--30-基础版"></a>

[返回开发板目录](../README.md)

PCB V1.0.1 使用 3.0 时选 `lckfb-szpi-esp32s3`（`xiaotai_app`）。同一块板的 [2.x 正式版 `lckfb-esp32s3`](../lckfb-esp32s3/README.md) 使用独立工程。不要混用两个工程的产物。

## 烧录

### 候选版整片安装

从 [rc.4 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.4) 下载 `v3.0.0-rc.4_lckfb-szpi-esp32s3_merged.bin`，对照同页 `v3.0.0-rc.4_SHA256SUMS.txt` 核验 SHA-256。板型或校验值不符就停止。

**整片包会覆盖 NVS（非易失存储）中的 Wi-Fi 和绑定。** 先备份，确认可重新配网、绑定后，用 USB 数据线接板上 USB Serial/JTAG 口，关闭串口监视器。用 esptool 将整片包从 `0x0` 写入，不能用应用槽地址。写入校验成功后重启，核对版本 `3.0.0-rc.4`（build 4）。

### 写入非活动槽

适用于已启用回退的兼容双槽板。先备份，读回板上分区表，确认 `nvs` 在 `0x9000`、`otadata` 在 `0x10000`，再读取启动记录。2.0.0 起的布局通常为 `ota_0` 在 `0x20000`、`ota_1` 在 `0x720000`。以实际读回值为准。仅写非活动槽和试启动记录可以保留原应用和存储区，跨版本配置兼容性待实板验证。

```sh
python3 -m esptool --chip esp32s3 -p <串口> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 -m esptool --chip esp32s3 -p <串口> --after no-reset read-flash 0x10000 0x2000 board_otadata.bin
python3 tools/firmware/app_only_flash.py <构建输出目录>/build --project <构建输出目录>/project --port <串口> --protect-below 0x20000 --after hard-reset --board-partition-table board_pt.bin --board-otadata board_otadata.bin
# 工具只打印写入计划。不要复制其他设备的槽地址。
```

按工具输出顺序执行。先写应用，校验成功后再更新 `otadata`。只完成第一步时，设备仍从原槽启动。布局不符或任一步失败就停止。

- **自动退回**：新固件正常启动后，若设备已绑定且选中了自动连接的 Wi-Fi（包括从旧固件读取的配置），要等本次登录后向云端上报设备资料成功，才会尝试确认。若设备未绑定或已确定没有可自动连接的网络，则在开机满 10 秒后尝试确认。确认前重启、崩溃或断电，下次开机回到原来的固件（待实板验证）。
- **不会退回的情况**：确认以后不再退回，联不上网也一样。
- **工具报 `has not confirmed itself yet`**：板上的固件还没确认，不能当退路。等串口日志出现 `confirmed valid (rollback cancelled)` 后再重新读 `otadata`，不要只按开机时间判断。

退回靠板上原有的引导程序，2.0.0 起的 2.x 固件都打开了这个功能。

### 本地构建的首次分文件写入

早期 3.0 单槽板可能报 `board has no app slot ota_0`，不要绕过检查。空板或确需改布局的单槽板先备份，核对同次构建的 `flasher_args.json`，再进入 `<构建输出目录>/build` 执行下列命令。它会写引导程序、分区表、启动记录和应用。确认清单未覆盖 `nvs` 后，仍须验证原配置能否沿用。

```sh
python3 -m esptool --chip esp32s3 -p <串口> write-flash @flash_args
```

对需保留原应用的 2.x 双槽板，只按非活动槽流程操作。无法启动时按住 BOOT 再按 RST 进入下载模式。

## 首次使用

正常上电或复位时请松开 BOOT，以免进入下载模式。应用启动后有约 0.2 秒的按键检查，期间误按 BOOT 不会中断启动。没有存过 Wi-Fi 时，屏幕亮起后显示“设备配网”：

1. 用手机连接屏上显示的热点 `XiaoTai-XXXX`，没有密码。手机提示“无互联网”是正常的。
2. 配网页没有自动弹出时，用浏览器打开 `http://192.168.6.1`。选择 2.4 GHz 的 Wi-Fi，填好密码后提交。
3. 联网后，按屏上的提示绑定设备。

已存的 Wi-Fi 连续 5 次连不上时，热点也会打开，原来存的设置保留。连上网并完成绑定后，默认进入 [LVGL 伴侣界面](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)，用 BOOT 键或触摸操作。开机时只初始化屏、背光和按键，音频和摄像头到用时才打开，没有开机自检。

## 规格

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-S3（ESP32-S3-WROOM-1-N16R8），16 MB Flash，8 MB 八线 PSRAM |
| 屏幕 | 320×240 LCD（ST7789，SPI） |
| 触摸 | FT5x06（I2C） |
| 按键 | BOOT（主按键） |
| 麦克风 | ES7210（I2C 0x41），TDM 4 槽，两路麦克风 + 一路回采参考 |
| 喇叭 | ES8311 + 功放（功放使能在 PCA9557 IO1 上） |
| 摄像头 | DVP，GC2145 或 GC0308 |
| 网络 | 2.4 GHz Wi-Fi，热点配网 |
| 级别 | T2 |

## 音视频参数

| 项 | 参数 |
|---|---|
| 采集 | ES7210，16 kHz 16 位，I2S0 TDM 4 槽（MIC1、参考、MIC2、空），MIC1/MIC2 增益 24 dB |
| 放音 | ES8311，16 kHz 16 位双声道，I2S0 标准模式（槽宽 32 位，与采集共用 BCLK）；音量 1–100 映射到 −49.5–0 dB，0 为静音 |
| 摄像头 | 320×240 YUV422，XCLK 20 MHz，帧缓冲 2 个在 PSRAM，DMA 单块上限 8 KB |
| 视频编码 | 软件 JPEG（esp_new_jpeg，4:2:0，质量 60），每帧单独成 MJPEG 关键帧；发出前过核心层 MJPEG 帧检查 |

## 环境与依赖

ESP-IDF 6.1（Xtensa 工具链 esp-15.2.0_20251204）。依赖组件由 [`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32s3/main/idf_component.yml) 钉版本（`esp_codec_dev` 1.6.2、`esp32-camera` 2.1.7、`esp_new_jpeg` 1.0.2、`mqtt` 1.1.0）。TiRTC SDK 只从官方组件仓取包并核对哈希，不进仓库。

## 原理图与硬件资料

硬件事实见 [`boards/lckfb/szpi-esp32s3/board.json`](../../../boards/lckfb/szpi-esp32s3/board.json) 与[板级说明](../../../boards/lckfb/szpi-esp32s3/README.md)；原理图以立创开发板官方资料为准。

## 开发

产品选择在 [`products/companion/product.json`](../../../products/companion/product.json)。

工程是各板共用的 [`firmware/esp-idf/app`](../../../firmware/esp-idf/app/CMakeLists.txt)，S3 的依赖版本和 `sdkconfig` 默认值在 [`firmware/esp-idf/common/chips/esp32s3`](../../../firmware/esp-idf/common/chips/esp32s3)。

默认界面和启动入口见[共用应用说明](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)。

改了 `board.json` 不用手工重新生成：每次构建都从清单生成板表和引脚，放在构建输出目录的 `project/generated/`。

`sdkconfig.defaults` 里有两条和摄像头有关的设置不要放开：`CAMERA_PSRAM_DMA` 保持关闭（驱动里有编译期检查），DMA 单块上限保持 8 KB（通话时内部内存不够分更大的块，由主机用例锁住）。

## 编译

```sh
python3 tools/tirtc_sources.py fetch esp32s3-idf6.1   # 只需取一次
. tools/activate_esp_idf.sh
python3 tools/build.py --board lckfb-szpi-esp32s3 --out <构建输出目录>
```

`<构建输出目录>` 须为空或不存在。工程生成在它的 `project/`，编译产物在 `build/`，应用文件是 `build/xiaotai_app.bin`。

第一条把 TiRTC 官方库取到 `tirtc-sdk/esp32s3-idf6.1`，构建时自动带上，日志里有一行 `tirtc: <库的路径>`。没有取库也能编译，但会打印 `WARNING`，编出的固件不能用 AI 对话、通话和实时查看。库放在别处时用 `--tirtc-dir <目录>` 指定，不想带时用 `--tirtc-dir=`。

带 TiRTC 时会叠加 `sdkconfig.tirtc`，换成官方库要求的 picolibc 和 1000 Hz 节拍。

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
```

维护旧版回归时，见[实战派 2.x 工具与 3.0 测试对照](legacy-tools.md)。

## 排查

- 烧完看不到开机日志：控制台在 USB Serial/JTAG 口上，换口或重新插拔后再开串口。
- 屏不亮：先看开机日志有没有 `hal live prepare failed`。屏的片选在 IO 扩展器（0x19）上，扩展器不应答时板表初始化就会失败。
- 触摸方向反了：板表里的 `touch_mirror_x` / `touch_swap_xy` 按实板再定。
- 没有声音：放音走 ES8311（0x18），采集走 ES7210（0x41），功放由扩展器（0x19）IO1 控制。当前固件不打印 I2C 应答地址，要用逻辑分析仪或另写的探测固件确认。
- 摄像头不出帧：摄像头到用时才打开，开机日志里没有它，要看打开摄像头那一刻的日志里的传感器 PID（GC2145 为 0x2145，GC0308 为 0x9b）；PID 不对多半是供电（扩展器 IO2）没打开或 XCLK 没起来。

## 验证状态与已知限制

- rc.4 已编译，待实板验证。前置提交 `49eda131` 的外部回声消除曾出现延迟和一次 WHIP `-40012`。复测时记录音频时延和推流错误。
- 早期固件的记录：板表还是手写 `board.c` 时，`3.0@231222c3` 和 `3.0@884f0778` 已实板验证，记录在 [#176](https://github.com/tangeai/xiaotai/issues/176)。测过屏、背光、触摸、按键、网页配网、首次绑定落盘和重启免重绑、AI 语音对话、摄像头远端出图与实时查看、设备对讲、微信语音和视频通话。
- 改为共享工程、生成板表和双槽分区以后，只重新测了下面“已实板验证”里的几项，其余要重新上板。
- 记录实板结果时注明板卡版次、应用校验值及逐项测试范围。

### 已实板验证

测的是 `3.0@cfd4c9b6`，带 TiRTC 2.6.3，登录默认服务地址。应用 2335056 字节，SHA-256 `98e0c1dcab6f2de4d3f02f193ac78e8c8928aa86d5282ec8868668b2aef361fb`。时间都从复位算起。

- **换分区**：从早期 3.0 的单应用分区整套写引导程序、分区表、`otadata` 和应用，写完正常启动，原来的 Wi-Fi 和绑定都在。四段的地址和“烧录”一节相同，用脚本逐段写入，没有直接执行 `write-flash @flash_args`。
- **启动槽**：从 `0x20000` 启动，软复位 5 次后仍在 `ota_0`。
- **启动和联网**：写完后第一次启动，1.3 秒出第一帧，3.8 秒连上网，6.9 秒上线。软复位 5 次都自己上线，用时 5.2 到 8.5 秒。
- **内部内存**：联网前空闲 148991 字节。上线后两分钟空闲 116199 字节，读 7 次都一样；最大连续块 69632 字节，开机以来最低 39828 字节。
- **串口和送屏**：出错都是 0 次。
- **初次设置**：清掉 Wi-Fi 和绑定后，自动打开配网热点。这一项看的是日志，没有用手机连过。

### 待实板验证

要人在场：

- 屏幕画面、颜色和方向，手指触摸，BOOT 键。
- 和小钛说话、喇叭声音和底噪、摄像头画面、设备和微信通话。IO 扩展器已改由 `hal/adapters/gpio_expander_pca9557.c` 驱动，要重点看功放和摄像头供电。
- 手机连热点、打开配网页、提交 Wi-Fi 密码、扫码绑定。
- 真断电重启。

要换板或另做准备：

- 整套写空板。
- 给装着 2.x 的板只换应用，绑定和 Wi-Fi 还在。
- 新固件确认前断电，能退回旧槽。
- 长时间运行。这次最长连续运行两分多钟。
- `cfd4c9b6` 之后合入的改动，包括 Wi-Fi 保存失败后自动再存（[#448](https://github.com/tangeai/xiaotai/pull/448)）。
