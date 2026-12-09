# M5Stack CoreS3-Lite

当前工程使用 **ESP-IDF v6.1.1**，目标为 K128-Lite、16 MB Flash / 8 MB **Quad PSRAM**。
完整步骤见[开发板指南](../../../docs/boards/m5stack-cores3-lite/README.md)。
硬件来源、冲突和旧工程参考理由见[资料说明](SOURCES.md)，证据等级见 `hardware-ir.json`。

```bash
. tools/activate_esp_idf.sh
python3 tools/build.py --board m5stack-cores3-lite --variant ili9342c
```

仅支持 ILI9342C，省略变体时也选择该面板。板级代码负责 PMIC/扩展器、GC0308、ES7210/AW88298、LCD 与触摸，
公共产品代码负责配网、绑定、AI、通话和房间。GPIO0 是音频时钟，不是业务按键。
当前发行与精确固件身份见下载页；本次构建验证不代表实板验收。
验证来源和遗留事项见[验证记录](VALIDATION.md)，不能使用立创板或 CoreS3-SE 的固件与验证结论。

## 可选外围设备

`ili9342c` 保持既有 320×240 RGB565 和 180° 旋转。可选的 `lcd-probe` 先在
GPIO37 双向数据线执行一次低速 RDDID 读取，再按 ILI9342 的已知响应选择驱动。
读错或响应未知时跳过 LCD 和触摸，不发送面板初始化序列。

接线与读取方式来自
[M5GFX 0.2.19 的 CoreS3 探测](https://github.com/m5stack/M5GFX/blob/53a7184601f3667b030ba141c58b87ce2acfaa2a/src/M5GFX.cpp#L1293-L1319)。
本项目仍只声明 ILI9342C 面板支持，`lcd-probe` 的 Lite 实板读回待验证。

`no-camera` 跳过摄像头，`no-display` 跳过 LCD 和触摸，`audio-only` 同时跳过三者。
`light-display` 用原屏展示联网、语音、音量、闭麦和连接错误，触摸输入不启用。
无屏与轻量模式使用语音和手机端入口。所有变体都依赖 ES7210 与 AW88298 双向音频。

### Port A 参考配件

- `audio-only-key` 启用外接常开按键。用干接点连接 Port A 黄色 G2 与黑色 GND。
  按键使用内部上拉；红色 5 V 和白色 G1 留空。单击沿用产品主键的开始/结束对话，
  双击沿用首联系人/拒接；上电按住与长按不触发动作。
- `oled-status` 仅选 SSD1306、128×64、I²C 地址 `0x3c`。Port A 黄色 G2 为 SDA，
  白色 G1 为 SCL，黑色 GND 共地。使用 3.3 V 供电及 3.3 V 总线上拉的模块，
  红色 5 V 不接。两种变体共用 Port A，单次构建只选一种。
- OLED 用英文短状态显示 Wi-Fi、对话、音量和闭麦；I²C ACK 仅确认地址有设备响应。
  配件均待实板验证。 [Port A 依据](https://docs.m5stack.com/en/core/CoreS3-Lite#pinmap)
