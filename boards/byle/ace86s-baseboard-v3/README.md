# ACE86S 模组 + 底板 V3

百里 ACE86S（BR28 / pi32v2）开发板，无屏、无摄像头、单麦单喇叭、一个按键。
产品能力以音频为主：AI 对话、设备呼叫、微信网络通话、H5 音频对讲、多人房间。

- 平台与构建：`platforms/byle/`、`firmware/byle/br28/ace86s-xiaotai/`
- 交互：`headless-key` + `layout_profile: none`
- 配网：BLE（`lnWIFI_ble_net_mode`），不是 SoftAP 门户
- 唤醒：复用百里 KWS 引擎，唤醒事件交给 xiaotai 启动 AI

完整使用说明见 [开发板指南](../../../docs/boards/ace86s-baseboard-v3/README.md)。
硬件接线、音频增益和按键定义仍需实板核对，未核对项在指南中以 TODO 标注。
