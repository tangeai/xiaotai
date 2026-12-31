# 立创实战派 ESP32-S31 先锋版 V1.3

仅代码适配与编译验证，尚未实物真机验证。硬件依据为
[#1157 的 V1.3 原理图核对记录](https://github.com/tangeai/xiaotai/issues/1157)，
不适用于同名 S3 板。选板文件为 `boards/lckfb/szpi-esp32s31/board.json`。

## 构建

激活 ESP-IDF v6.1.1 后，在仓库根目录执行：

```sh
python3 tools/tirtc_sources.py fetch esp32s31-idf6.1
python3 tools/build_3_0.py --board boards/lckfb/szpi-esp32s31/board.json \
  --product products/companion/product.json --s31-single-slot --out out-szpi-s31
```

输出目录须为空。板级默认配置使用 CH343P 串行控制台（115200 8N1），
关闭原生 USB CDC。16 MiB Flash 仅有一个应用分区，起点 `0x10000`，
容量 15 MiB；不能按双槽 OTA 流程升级或回滚。

## 待实板验证

1. 核对冷启动、绑带采样、16 MiB Octal PSRAM、BOOT 按键与重复复位。
2. 测量 TG28-ESP 的 BLDO2（屏和触摸）先于 BLDO1（音频）上电，
   两路均为 3.3 V。已开启的电源轨若电压不符，初始化应失败，不热切换。
3. 检查 ST7789 横屏 320×240 四色、低有效背光与 FT6336 四角坐标。
4. 检查 ES8389 的 16 kHz、64fs 位时钟、双麦通道与固定 24 dB 增益，
   测量 NS4150B 使能脚与 ALDO4 的启停时序，试听录放音和爆音。
5. 验证无线配网、云端绑定、掉电恢复和真人双向 AI 对话。

未接入摄像头、惯性传感器、存储卡及外部时钟芯片，不声明硬件回声参考。
摄像头电源 ALDO2 为 2.8 V，本次不改动。
