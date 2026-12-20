# net/ · ④a 云服务与传输

先读根目录 [AGENTS.md](../AGENTS.md) 与 [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) 第 5.4、6 节。检查用 [layer-l3-net](../skills/layer-l3-net/SKILL.md) 与 [check-sdk-and-packaging](../skills/check-sdk-and-packaging/SKILL.md)。

## 可做

- 云服务语义接口、HTTP/MQTT 通道、可插拔音视频传输积木、统一普通数据通道。
- 仅在 `net/rtc/tirtc/` 内集成官网 TiRTC 包，并登记来源与 SHA-256。
- 与 ④b 只交换已封装的标准媒体帧。

## 不可做

- 不在 `net/rtc/tirtc/` 以外引用 TiRTC 头或 `TiRtc*` 符号。
- 不修改 TiRTC SDK，不私下重新打包外发。
- 不在本层做编解码、AEC、抖动缓冲或其他媒体处理。
- 不替 ② 做拒接、挂断等业务决定；回调只投递事件。
- 不采用 WebSocket 作为当前通信积木。

## 本层接口

- 云服务语义接口、传输积木契约、数据通道契约、`xiaotai/rtc_backend.h`。
- 公开头不得泄露 TiRTC 或原厂类型。

## 验证

- 主机测试覆盖重连、去重、迟到回调与数据通道回退。
- 运行 `python3 tools/tirtc_sources.py check` 与 `bash tools/check.sh`。
- 网络或实时音视频行为未上板时记「待实板验证」。
