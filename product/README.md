# XiaoTai shared product core（2.x 产品核心与跨版本共享资产）

> **版本定位**：本目录中的 `src/`、`include/` 与 `interaction/` 为 **2.x 现行固件**（以及尚未迁出的过渡工程）使用的共享产品核心代码。
> **3.0 共享框架入口**：实时通话、AI、房间与会话状态机位于 [`core/live/`](../core/live/README.md)（配合 `core/cloud/`、`core/media/`），各产品策略清单统一声明在 [`products/`](../products/README.md)（如 `products/companion/product.json`）。
> **共享资产**：[`product/assets/`](assets/README.md)（字库、图标、唤醒模型、表情与提示音资源）继续由 2.x 与 3.0 工程共同使用，不属于待移除遗留代码。

This directory contains 2.x product behavior that is independent of a chip SDK,
RTOS, board pin map, display controller, audio driver, or TiRTC port.

Current shared modules:

- `xiaotai_runtime`: single-session ownership, generations, deadlines, incoming
  call admission, and remote-view policy.
- `xiaotai_call_protocol`: bounded device-call and WeChat-VoIP JSON wire codec.
- `xiaotai_call_state`: retained device/VoIP credentials, outbound callback
  correlation, stale-callback suppression, and call-identity matching.
- `xiaotai_contacts`: bounded contact caches, channel replacement,
  platform-ordered `contacts[0]` and first-of-channel selection, and AI/name
  intent resolution.
- `xiaotai_ai_view`: AI caption grouping, UTF-8 truncation, emotion fallback,
  and presentation throttling independent of a display implementation.
- `xiaotai_ai_protocol`: AI JSON-RPC request encoding, command routing, and
  negotiated audio-profile validation.
- `xiaotai_video_pacer`: source-to-uplink frame pacing that preserves keyframes.
- `xiaotai_room`: assignment, token, presence lease, join protocol, participant
  snapshot, and push-to-talk state behind an explicit platform port with typed
  diagnostics supplied to the platform adapter.
- `xiaotai_signal`: MQTT platform notification decoding into borrowed,
  typed views shared by every chip adapter.
- `xiaotai_aquarium`: experimental one-to-one visit state, bounded basic-scene
  codec, authoritative host snapshots and guest persistence isolation. Native
  host simulation is available; ESP links it only with CONFIG_STARTER_AQUARIUM.
  CoreS3-Lite has a local candidate; other adapters still need validation.
- `xiaotai_media_contract`: canonical H5, AI, device-call, WeChat-VoIP and
  room stream IDs, codecs, sample rates and frame sizes.
- `xiaotai_intent`: chip-neutral logical input intents. Board button, voice and
  touch adapters translate physical events into this vocabulary before they
  reach product coordination.
- `interaction`: capability-based product interaction profiles for touch,
  display-with-buttons, and headless products.

Chip projects link the sources under `src` and provide platform adapters around
them. Do not add SDK headers, board conditionals, sockets, tasks, mutexes, or
media drivers here.

Add portable host tests under `tests` whenever shared behavior changes; each
consuming chip project must also pass its native build and contract checks
before the behavior is considered integrated.

Run the repository-level product and board checks with:

```bash
python3 -m unittest discover -s tools/tests -v
```

For 2.x chip projects, platform-independent behavior belongs here first, while
chip projects retain only SDK lifecycle, transport, media, hardware, tasking,
and rendering adapters.

For 3.0 development, implement business state machines under
[`core/live/`](../core/live/README.md) and declare product-level policies under
[`products/`](../products/README.md); do not fork product contracts inside board
or chip firmware projects.
