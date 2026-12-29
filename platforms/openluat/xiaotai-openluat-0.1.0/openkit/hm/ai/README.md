# AI 对话与联系人呼叫

设备绑定并配置 AI 角色后，可从首页进入语音对话并查看字幕。通话插件使用 `call_contact`，按联系人名称或 ID 发起请求，默认视频，也支持指定语音。配置和设备操作见 [AI 呼叫配置](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/AI%E5%91%BC%E5%8F%AB%E5%BE%AE%E4%BF%A1%E4%B8%8E%E8%AE%BE%E5%A4%87%E9%85%8D%E7%BD%AE%E8%AF%A6%E8%A7%A3.md) · [设备操作](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/docs/%E5%BD%93%E5%89%8D%E8%AE%BE%E5%A4%87%E6%93%8D%E4%BD%9C.md#ai)。

[tirtc_ai.c](tirtc_ai.c) 管理对话、字幕和音频会话。[ai_call_protocol.c](ai_call_protocol.c) 解析呼叫请求，匹配通讯录中的唯一联系人，再将请求交给通话模块。设备收到来电、断网或解绑时，取消已失效的请求。

AI 使用 16 kHz 单声道 Opus，上行以 20 ms 编码。播报、缓冲和硬件尾音期间暂停上行。KEY2 可打断当前播报并继续同一会话。设置页中的音量、麦克风增益和开关同时作用于 AI 对话。[音频适配](../media/README.md)
