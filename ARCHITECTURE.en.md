# XiaoTai Architecture and Development

[Quick start](README.en.md) · [Architecture and development](ARCHITECTURE.en.md) · [Contributing](CONTRIBUTING.en.md) · [All documentation](docs/README.en.md)

[中文](ARCHITECTURE.md) · [English](ARCHITECTURE.en.md)

To extend the ring timeout in XiaoTai 3.0, start with the product manifest. To replace an audio chip, start with the board manifest. To diagnose one-way audio, follow a frame through the session, transport and media pipeline.

## Product capabilities

XiaoTai is the default reference product. It requires AI conversation and device calls. WeChat calls, group intercom, H5 (browser) live view and talkback, and video calls are optional. Check the selected product, board capabilities and build settings together.

| Question | Where to look | Example |
|---|---|---|
| What does the product allow? | [XiaoTai manifest](products/companion/product.json) | Manual answer, a 30-second timeout and audio fallback on a video mismatch |
| What is fitted? | [CoreS3-Lite manifest](boards/m5stack/cores3-lite/board.json) | Display, touch, audio devices and buses |
| How does input become an action? | [Contact UI](app/companion_ui/src/companion_contacts.c) | The home phone icon opens authorization, details or a list based on contact count. The physical shortcut prefers the first WeChat contact. |

[Doorbell](products/doorbell/product.json), [elderly care](products/elderly-care/product.json) and [voice-only](products/voice-companion/product.json) use the same contracts. In the last example, `voice-companion` is the product, `headless-key` the interaction profile and `headless_key` the application.

## Layers

The design aims to select policy in `product.json`, swap supported peripherals in `board.json`, isolate chip ports and deliver UI updates separately as `ui.bin`. New devices still need drivers. Check the target build for UI package loading and validation support.

Solid arrows mark key calls. Dotted arrows show events or data. Layer ③ arbitrates resources. Layers ④a and ④b work independently. See sections 1.4, 5 and 6 of the [architecture requirements v2.1 (Chinese)](docs/framework/architecture/prd-framework-architecture.md) for the full dependency matrix.

```mermaid
flowchart TB
    UI["① Interaction"] -->|Registered actions| B["② Business state machines"]
    B -.->|Events and snapshots| UI
    B -->|Acquire and return| R["③ Resource arbitration"]
    B -->|Service API| N["④a Cloud and transport"]
    B -->|Media control| M["④b Media pipeline"]
    N -.->|Downlink frames| M
    M -.->|Uplink frames| N
    M --> H["⑤ Peripheral abstraction"]
    H --> D["⑥ Device drivers"]
    H -->|Integrated devices| P["⑦ Chip interfaces and native projects"]
    D -->|Buses| P
    N -->|Network| P
```

### Directory guide

| Module | Current entry points | Responsibilities and limits |
|---|---|---|
| ① Interaction | [app/](app/) · [UI contract](common/framework/include/xiaotai/ui_contract.h) | `ui_core`, `companion_ui`, themes, `status_panel`, `headless_key`, `lua_ui` and `desk_console` use actions and snapshots. UI code and Lua have no direct network, file or device access. |
| ② Business logic | [core/live/](core/live/) · [cloud/](core/cloud/) · [identity/](core/identity/) | Portable C state machines own sessions, binding and identity. Wire fields belong in ④a. [desk](core/desk/CMakeLists.txt) still includes live logic and desktop samples. |
| ③ Sessions and resources | [common/framework/](common/framework/) · [Lease consumer](core/live/src/session_lease.c) | Microphone, speaker, camera, display and link have independent leases. Business logic decides when to answer. |
| ④a Cloud and transport | [net/api/](net/api/) · [net/rtc/](net/rtc/) · [net/src/](net/src/) | Cloud protocols, signaling and transport. Only the [TiRTC adapter](net/rtc/tirtc/) can call the TiRTC software development kit (SDK). |
| ④b Media | [core/media/](core/media/) · [Analysis plugins](core/media_plugins/) | Currently under `core/` with ④b rules. Codecs, echo cancellation, jitter buffers, synchronization, local recording and prompts. |
| ⑤ Peripheral abstraction | [boards/](boards/) · [hal/include/](hal/include/) · [hal/src/](hal/src/) | Logical devices and capabilities. Public headers hide vendor types. |
| ⑥ Portable drivers | [hal/drivers/](hal/drivers/) | Control drivers register by model and use only common bus, system, delay and logging interfaces. |
| ⑦ Chip interfaces and projects | [port/](port/) · [firmware/](firmware/) | Implement optional interfaces by capability. Native projects handle minimal startup, generated board tables and project configuration. |

[Common services](common/) provide events, logging and storage. The [composition root](assembly/live_start.c) wires modules together. ESP-IDF, Beken and Linux keep separate projects in `firmware/esp-idf/app/`, `firmware/beken/app/` and `firmware/linux/app/`. Product policy stays outside them.

For 2.x, see the [runtime](product/README.md), [platform interfaces](platforms/common/README.md) and [S3 project](firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/ARCHITECTURE.md) in Chinese. Check build references before moving [shared assets](product/assets/) or platform dependencies still used by 3.0.

## Session and media lifecycle

Check admission, resource grants and readiness for each media direction. This example covers a network session. Local recording and prompts can run offline.

```mermaid
sequenceDiagram
    participant B as ② Business logic
    participant R as ③ Arbiter
    participant N as ④a Transport
    participant M as ④b Media
    B->>R: Request session resources
    opt Conflict and preemption allowed
        R->>R: Notify holder and wait for return
    end
    R-->>B: Grant leases
    B->>N: Connect
    N-->>B: Connected
    B->>M: Prepare local media
    N-->>B: Confirm acceptance and subscriptions as required
    B->>M: Enable ready directions
    M-->>N: Uplink frames
    N-->>M: Downlink frames
    B->>M: Stop sending and handle queued audio by exit reason
    B->>N: Disconnect and wait for cleanup
    B->>R: Return session leases
```

If a lease is unavailable, wait or reject according to policy. After connection, check subscriptions and the first frame in each direction. On failure or cancellation, release acquired resources. Check generations on callbacks and returns so an old connection cannot release a new session’s resources.

## Service entry and session priority

XiaoTai separates an incoming call alert from media ownership. A device or WeChat call occupies the pending slot and alerts the user. AI, H5 or group intercom continues until the user answers.

```mermaid
flowchart TB
    A["Incoming call"] --> Q{"Call pending or active?"}
    Q -->|Yes| Busy["Return busy"]
    Q -->|No| Ring["Record pending call and keep current session"]
    Ring --> Act{"User action"}
    Act -->|Reject or timeout| Clear["Clear alert and keep session"]
    Act -->|Answer| Stop["Stop conflicting media and wait for release"]
    Stop --> Room{"In a group room?"}
    Room -->|Yes| Keep["Retain room assignment"]
    Room -->|No| Call["Acquire resources and enter call"]
    Keep --> Call
    Call --> EndCall["No automatic return to room by default"]
```

A room assignment records membership. Its media connection carries live audio. Answering disconnects room media and signals absence while retaining the assignment. See `resume_room_after_call`, [priorities (Chinese)](docs/product/PRODUCT_REQUIREMENTS.md#5-状态优先级) and [room logic](core/intercom/src/live_session_room.c).

## Audio and video contract

Uplink leaves the device. Downlink reaches it. Identify the service and stream direction before checking negotiated codecs.

| Service | Uplink | Downlink |
|---|---|---|
| H5 live view and talkback | Audio 10, video 11 | Audio 14 |
| Device calls | Audio 10, video 11 | Audio 10, video 11 |
| WeChat calls | Audio 0, video 1 | Audio 0, video 1 |
| AI and group intercom | Audio 1 in each session | Audio 1 in each session |

If the browser hears the device but the device is silent, check local playback readiness and the device subscription to stream 14. The browser subscription to stream 10 opens only the uplink.

Shared 3.0 microcontroller builds default to mono G.711 A-law at 8 kHz. A 20 ms payload is 160 bytes. Linux with `XIAOTAI_LIVE_PACKET_AUDIO` uses Opus at 16 kHz both ways for AI. Room audio uses A-law at 8 kHz up and Opus at 16 kHz down.

Compare build flags, advertised capabilities and actual frames with the [media contract (Chinese)](docs/product/MEDIA_CONTRACT.md).

## Acoustic echo cancellation

Acoustic echo cancellation (AEC) uses the pulse-code modulation (PCM) samples actually played by the speaker as its reference. It removes echo from microphone audio before encoding. A 16 kHz capture path can feed an 8 kHz network stream.

If remote users hear themselves, compare sample rates, channels and frame lengths. Then inspect playback delay, reference underruns and backlog. Test single and simultaneous speech on the same board and firmware to check that local speech remains clear.

## Boards, variants, and evidence

Each build selects one board ID and one variant. Select the product separately. The LCKFB ESP32-S3 has two project IDs. Use [lckfb-szpi-esp32s3 (Chinese)](docs/boards/lckfb-szpi-esp32s3/README.md) for 3.0 or [lckfb-esp32s3](docs/boards/lckfb-esp32s3/README.en.md) for 2.x. Check partitions before choosing a package.

- `board.json` describes build inputs. For `peripherals`, `required`, `optional` and `absent` describe expected assembly. Omission leaves the device unspecified.
- [Hardware IR](boards/m5stack/cores3-lite/hardware-ir.json) or a probe report records devices, wiring, sources and evidence grades.
- Hardware results identify board revision, variant, commit, firmware version, SHA-256 checksum, steps and outcomes. Test other images and variants separately.

## Development paths

| Task | First step | Verify |
|---|---|---|
| Change ring duration | Trace `ring_timeout_s` from `products/<id>/product.json` to its [consumer](core/live/src/live_business.c) | Timeout clears the pending call and preserves other products’ policies |
| Add a page | Read the UI contract and [Lua API (Chinese)](app/lua_ui/API.md) | Registered actions are reachable and missing hardware has a fallback |
| Change audio hardware | Check an [existing driver (Chinese)](hal/drivers/es7210/README.md) and [board procedure](CONTRIBUTING.en.md#adding-a-board) | Buses, power, capture and playback |
| Port a chip | Follow the [platform procedure](CONTRIBUTING.en.md#adding-a-chip-platform) | Minimal startup, optional capabilities, first board build and hardware tests |

## Validation

Run manifest and boundary checks, then host tests from the repository root. The dry run shows the build selection. If it warns that the TiRTC SDK is missing, follow the board guide to install dependencies. Verify the target and remove `--dry-run` to compile.

```bash
python3 tools/build.py --validate
python3 tools/check_3_0_boundaries.py
python3 tools/run_3_0_host_tests.py
python3 tools/build.py --board lckfb-szpi-esp32s3 --dry-run
```

Record host checks, target builds and hardware-in-the-loop (HIL) tests separately. Follow the [test guide](tests/README.en.md) to verify startup, peripherals and affected services. Keep failure logs and recovery steps.

## Further reading

[Contributing](CONTRIBUTING.en.md) · [Board catalog](docs/boards/README.en.md) · [Architecture decisions (Chinese)](docs/adr/README.md) · [Skill guide (Chinese)](docs/skills/Skill清单与推荐指南总览.md) · [Glossary](docs/glossary.en.md)
