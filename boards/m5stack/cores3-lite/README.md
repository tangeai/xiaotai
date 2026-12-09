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
