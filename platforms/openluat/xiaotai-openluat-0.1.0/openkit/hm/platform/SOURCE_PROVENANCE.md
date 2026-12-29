# Platform source provenance

Upstream: [tangeai/xiaotai-lierda](https://github.com/tangeai/xiaotai-lierda/tree/f159bfd3e82cc514dfe6b5b2269b2c96fa8e8f93/examples/L_CT4IT00_YP00W_01_V04/tirtc), fixed commit `f159bfd3e82cc514dfe6b5b2269b2c96fa8e8f93`.

| Local file | Upstream path | Adaptation |
| --- | --- | --- |
| `device_binding.c` | `src/device_binding.c` | Preserve discovery/report/grant/NVM/token flow; remove unrelated AI request API and hardware power/reboot behavior; add network epochs, bounded UI snapshots, real SIM guard and verified cleanup. |
| `device_binding.h` | `include/device_binding.h` | Narrow public identity, worker and snapshot contract; remove unrelated AI API. |
| `formal_mqtt.c` | `src/formal_mqtt.c` | Preserve core MQTT transport and routing; remove incompatible private RX buffer patch; fix reconnect receive gate; verify actual async completion and serialize shared pool reuse. |
| `formal_mqtt.h` | `include/formal_mqtt.h` | Preserve router interface; add lifecycle-owner cleanup gate. |
| `json_guard.h` | `include/json_guard.h` | Preserve bounded-depth parsing guard. |

Original copyright and provenance notices remain in the adapted files. On 2026-09-28, the project maintainer unified Tange-owned adaptations under the [MIT license](../LICENSE). The historical upstream MIT and Apache-2.0 texts are retained in `LICENSES/`. Vendor and third-party materials retain their own terms. [Product license scope](../THIRD_PARTY_NOTICES.md)

`tirtc_platform.c`, `tirtc_platform.h` and `platform_internal.h` implement the board's UI and network adapter. `tirtc_mqtt_compat.c` and `tirtc_mqtt_compat.h` verify compatibility with the MQTT library from the external, pinned F9D_D SDK. The build validates the supported ABI before using the adapter. [Board ABI checks](https://github.com/tangeai/xiaotai-lierda/blob/aff8e2bd5b144cdeac9b48026d52a76959e431ab/examples/NT26FxDx_OpenKit/TiRTC-EC718HM-Pro/boards/f9d_d/abi.mk)
