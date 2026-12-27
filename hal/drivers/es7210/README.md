# ES7210 控制面

依据 [Everest ES7210 Rev 21.0](https://files.waveshare.com/wiki/common/ES7210_DS.pdf)
第 4–8、12–25 页。AD1/AD0 选择七位地址 0x40–0x43。第 20 页的
0x3D/0x3E 是型号 0x72/0x10，必须同时匹配。0x3F 是两个四位版本字段，
默认 0，手册未列版本白名单，完整保留 0x00–0xFF，不据此推断硅版本兼容性。
全零、全 FF 和任一型号字节不符均在写入前退出。

仅覆盖 3.3 V、外部同步时钟、从模式、16 kHz、16 位、MCLK 4.096 MHz。
标准 I2S 每线两槽，SCLK 512 kHz，SDOUT1 输出 MIC1/2，SDOUT2 输出 MIC3/4。
TDM I2S 四槽共用 SDOUT1，SCLK 1.024 MHz，顺序为 MIC1/3/2/4。
时钟系数与 0x14/0x15 的低两位静音控制交叉核对了
[既有依赖的实现](https://github.com/espressif/esp-adf/blob/af7b72fb2b73d4f513d3cede01c13518ab216735/components/esp_codec_dev/device/es7210/es7210.c)，
公开手册未展开这两个静音字段，待实板验证。掩码和增益按物理 MIC 排列，
回采占用相应输入，不重排槽位。增益单位为 0.5 dB，允许 0–33 dB 每 3 dB
一档及 34.5、36、37.5 dB，禁用通道也校验。

- [CoreS3-Lite 原理图复核](../../../boards/m5stack/cores3-lite/OFFICIAL_AUDIO_REVIEW.md)
  及同目录 board.json 采用七位地址 0x40，选择 MIC1 和 MIC3，
  MIC3 为 0 dB 电气回采。板级资料与现有驱动可交叉核对，未在此探测实物。
- [SZPI V1.0.1](../../../boards/lckfb/szpi-esp32s3/README.md)
  及 hal/drivers/esp-idf/audio_es8311.c 使用 0x41、四槽、MIC1/2 为 24 dB、
  MIC3 回采。旧版 boards/lckfb/esp32s3/board_adapter.c 的地址 0x82 同样
  对应 0x41。现有板级配置不等于每块实物的装配证据。

调用者独占端点并维持电源与时钟，输入参数在调用期间保持不变。
打开后静音。待机或故障隔离后仅可关闭，关闭成功才可撤钟或重新打开。
增益与静音失败时尝试恢复全部已触及寄存器，无法保证过程无瞬态。
总线失联时无法保证硬件已关断，需保留资源重试关闭。实例字段为私有状态，
不得并发读取。

生成板在 16 kHz 下由 `hal/drivers/esp-idf/audio_es8311.c` 装配控制面，
与其他器件共用串行化 I²C 总线。播放先启钟，ES7210 配置完成并解除静音后再开采集。
采播通过 ⑦ PCM 通道传输。AW88298 工厂的非 16 kHz 调用保留原有 SDK ADC 配置。
