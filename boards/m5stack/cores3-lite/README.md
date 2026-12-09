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

## 原配与可选外围设备

`ili9342c` 对应 K128-Lite 原配硬件，固定 ILI9342C 驱动，逻辑 320×240 RGB565、
180° 旋转。默认不读取 ID。板级保留已知 GPIO37 双向总线上的单次 RDDID 读回实现，
供明确使用该接线的硬件选用。触控初始化失败时可退到轻量状态，显示不可用时语音继续。

ES7210 麦克风与 AW88298 扬声器必需。AEC 使用 MIC1 与扬声器电气回采。
GC0308 仅在获准的视频会话启动，验证 320×240 RGB565 首帧后才发送最多 8 fps
的 MJPEG。初始化或验帧失败时撤回视频支持，语音继续。

板级 SSD1306 参考驱动实现通用的四行文字状态接口，适用 128×64 和已声明的 I²C
地址 `0x3c`。原配板未配置此附件。Port A 的 SSD1306 和外接业务键原型均待实板验收，
两者不可同时占用 Port A。 [Port A 依据](https://docs.m5stack.com/en/core/CoreS3-Lite#pinmap)
