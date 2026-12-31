# Build identity

## 3.0 shared project

Use the [board guide (Chinese)](README.md#编译) to prepare the SDK. From the repository root run:

```sh
python3 tools/build.py --board lckfb-bk7258 --product products/companion/product.json
```

The dispatcher supplies the variant, output and generated directory to [the shared build script](../../../firmware/beken/app/tools/build.sh). Check `VERSION` and `firmware/beken/app/build/lckfb-bk7258/companion/default/out/all-app.bin` for this build.

The shared script applies station networking and microphone DMA/FIFO fixes from [its own patch directory](../../../firmware/beken/app/tools/patches). The TCP and camera patches below belong to the earlier project.

## 2.x project reference

The following values describe the legacy platform build. For [rc.4](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.4), check the release manifest and digest separately.

| Item | Locked value |
| --- | --- |
| Product | XiaoTai for LCKFB BK7258 |
| Board | Default LCKFB BK7258 development board configuration |
| Platform SDK | Official BK-AVDK SMP `release/v3.1.1.10` (fetched from Gitee) |
| Platform SDK commit | `398cab28b938e69ba2071a597daf00845dd080b6` |
| TiRTC | TiRTC-Nano v2.6.3 mini (delivered manifest label) |
| TiRTC embedded runtime version | `v2.6.3-22271f54` |
| TiRTC package | `tirtc__beken-bk7258__gcc-arm-none-eabi-10.3-2021.10__v2.6.3__mini` |
| TiRTC target | `beken-bk7258`, built for BK-AVDK `3.1.1.10-official-398cab28` |
| TiRTC archive SHA-256 | `77b2b91c1d98cfd3035b61d3f453541deff0eacc3b7df34fada1d55abcc55478` |
| TiRTC crypto provider | Official BK SDK `psa_mbedtls` component, Mbed TLS 3.5.2; no bundled/project-vendored Mbed TLS |
| TiRTC HTTP SSL | Disabled by the package (`SSL=disabled`) |
| TiRTC media DTLS | Disabled by the package (`DTLS=disabled`); current sessions also use `use_dtls=0` |
| AP platform transport | Discovery at `http://ep-open.tangeopen.com/services`; this open deployment returns `http://` REST/TiRTC and `mqtt://` MQTT endpoints |
| lwIP active TCP PCB limit | 12 (project patch over the official SDK default of 8) |
| Camera video profile | GC0308 VGA, 20 MHz MCLK, H.264 20 fps, quality level 2, 30-frame GOP |
| Toolchain | GCC Arm None EABI 10.3.1 |
| ABI | Cortex-M33, FPv5-SP-D16, hard-float |
| Images | BK7258 AP + CP + bootloader package |
| Flash | 8 MiB configured address space; runtime JEDEC identification pending |
| PSRAM | 16 MiB |
| SRAM | 640 KiB total configured region across AP/CP/shared areas |

The local `bk_avdk_smp_v3.1.1.8_20260605` delivery is modified reference
material and does not define this identity. The TiRTC package is vendored under
`platforms/beken/third_party/tirtc`（仓库根目录相对路径）.

Its private media security implementation remains inside that package. A build
with another platform SDK, compiler ABI, TiRTC archive, or memory map is a
different artifact and must be validated again.

The earlier `release/v3.1.1.8` probe reports remain historical observations;
they do not verify this SDK and TiRTC pair on hardware. This upgrade is a
controlled candidate for the AP heartbeat issue until the same board passes
long-run and media-session tests.

The active archive is the package built for the official SDK Mbed TLS 3.5.2
ABI. Its TiRTC SSL and DTLS features are disabled; the platform provider is
still required for the archive's AES, DES, SHA and MD5 references.

Older archives are not valid A/B candidates because their feature and crypto ABI
contracts differ even when the final link succeeds. The one-object SDP
compatibility experiment has been retired. Runtime video behavior must be
revalidated with this complete replacement archive before further bisection.

The legacy `platforms/beken/tools/build.sh` applied
`platforms/beken/tools/patches/bk-avdk-lwip-tcp-pcb-12.patch`.

This changes `MAX_SOCKETS_TCP` from 8 to 12, which also changes
`MEMP_NUM_TCP_PCB` from 8 to 12 and `MEMP_NUM_NETCONN` from 20 to 24. It does
not increase the configured 80 KiB lwIP heap or the per-connection TCP windows.

`platforms/beken/tools/patches/bk-avdk-gc0308-20fps.patch` changed the official GC0308 profile
from 24 MHz/FPS25 to 20 MHz/FPS20.

The legacy product requested FPS20 from DVP and the
H.264 timing block, sent every encoded frame, and reported measured fps/kbps at
runtime. This clock-derived frame rate remains subject to board measurement.

`tools/patches/bk-avdk-touch-read-failure-release.patch` changes the official
FT6336 polling path so an actual controller read failure emits at most one
synthetic release for an active contact.

This prevents a lost physical release from leaving push-to-talk or navigation
pressed while avoiding repeated release events when the application queue is
merely empty.

`tools/patches/bk-avdk-wifi-skb-dequeue-guard.patch` hardens the official CP
Wi-Fi temporary transmit queue against a broken `next`/`prev` chain observed
during media disconnect.

It detaches the current SKB for the original caller's send/free path and resets
the damaged batch head instead of allowing `__skb_unlink` to dereference
address `0x4` and reboot the device.

`bk-avdk-ap-tx-owned-buffer.patch` gives every AP netif TX a separate contiguous
buffer and initialized IPC descriptor. It preserves the source pbuf and balances
references on queue and allocation failures.

`bk-avdk-wifi-command-list-mutex.patch` serializes pending-command insertion
with the mutex already used by RX confirmation and timeout removal; the
header-local spinlocks are different objects in TX/RX.

`bk-avdk-pbuf-owner-diagnostics.patch` records the direct caller when CP attempts
to free an AP SRAM pbuf, without suppressing the existing heap assertion.
