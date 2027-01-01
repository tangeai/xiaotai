# M5Stack CoreS3-Lite

[v3.0.0 正式版下载与 SHA-256](../../../docs/downloads.md#sha-256) · [安装指南](../../../docs/boards/m5stack-cores3-lite/README.md)。按 `m5stack-cores3-lite` 选包，重启后核对 `3.0.0`（build 1000）。

[中文详页](../../../docs/boards/m5stack-cores3-lite/README.md) · [English guide](../../../docs/boards/m5stack-cores3-lite/README.en.md) · 固件版本与验证范围以详页为准。

当前工程使用 **ESP-IDF v6.1.1**，目标为 K128-Lite、16 MB Flash / 8 MB **Quad PSRAM**。
完整步骤见[开发板指南](../../../docs/boards/m5stack-cores3-lite/README.md)。
硬件来源、冲突和旧工程参考理由见[资料说明](SOURCES.md)，证据等级见 `hardware-ir.json`。

```bash
. tools/activate_esp_idf.sh
python3 tools/build.py --board m5stack-cores3-lite --out output/cores3
```

输出目录须为空或不存在。唯一变体是 `default`，面板固定为 ILI9342C。板级代码负责 PMIC/扩展器、GC0308、ES7210/AW88298、LCD 与触摸，
公共产品代码负责配网、绑定、AI、通话和房间。GPIO0 是音频时钟，不是业务按键。
当前发行与精确固件身份见下载页；本次构建验证不代表实板验收。
验证来源和遗留事项见[验证记录](VALIDATION.md)，不能使用立创板或 CoreS3-SE 的固件与验证结论。

## 原配与可选外围设备

`ili9342c` 是面板驱动名，对应 K128-Lite 原配硬件，固定 ILI9342C 驱动，逻辑 320×240 RGB565、
180° 旋转。驱动按原配参数直接初始化。触控初始化失败时可退到轻量状态，显示不可用时语音继续。

ES7210 麦克风与 AW88298 扬声器必需。AEC 使用 MIC1 与扬声器电气回采。
GC0308 仅在获准的视频会话启动，验证 320×240 RGB565 首帧后才发送最多 8 fps
的 MJPEG。初始化或验帧失败时撤回视频支持，语音继续。
