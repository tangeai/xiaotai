# ESP32-P4 TiRTC Mini SDKs

| 芯片适配 | 供应方 ESP-IDF | SDK 目录 | 包标识 |
| --- | --- | --- | --- |
| rev < 3，微雪 4.3 寸 rev v1.3 | 6.1.1 | [rev-lt3-idf6.1.1](rev-lt3-idf6.1.1/README.md) | v2.6.3 |
| rev 3.x，最低 v3.1（MIN_301） | 6.1.1 | [rev-ge3-idf6.1.1](rev-ge3-idf6.1.1/README.md) | v2.6.3 |
| rev 3.x，使用 RISC-V B 扩展 | 6.0.3 | [rev3-idf6.0.3](rev3-idf6.0.3/VERSION.md) | v2.6.3 |

板级 Hardware IR 的 toolchain.tirtc 记录包目录和归档 SHA-256。构建同时从所选目录取头文件、ABI 契约和静态库。应用与 SDK 的 ESP-IDF 版本分别记录。

新包的供应方标识为 `rev_ge3`，README 中同时出现了旧版芯片的描述。按供应方明确列出的 `CONFIG_ESP32P4_REV_MIN_301=y` 和库对象的 RISC-V B 扩展接入，早期 rev v1.3 使用 `rev-lt3`。rev v3.0 的兼容性待供应方确认。
