# XiaoTai firmware release policy

[中文](release-policy.md) · [English](release-policy.en.md)

For stable firmware, use the [per-board index](../downloads.en.md). To verify a prerelease, choose assets from the matching [GitHub Release](https://github.com/tangeai/xiaotai/releases) and check what they overwrite. **Never flash a full image to Mosaico. Use the Luckfox USB ZIP only for first installation.**

## Timeline and versions

| Branch | Purpose | Release boundary |
|---|---|---|
| `main` | Default stable release line synchronized from `3.0` by maintainers | Only release PRs labeled `release`. Run stable index tools here. |
| `3.0` | Fixes, necessary tests and documentation corrections | Verify the exact commit synchronized with `main` before building candidates |
| `3.1` | Features, new boards, chips and drivers | Validate separately from 3.0 candidates |
| `2.1` | Urgent legacy fixes | Confirm availability, target the matching branch and port fixes separately as needed |

Developers branch from the target line. See [Contributing](../../CONTRIBUTING.en.md#branch-pr-and-release-workflow) for the single version label. Publishers use a clean checkout, record the integrated commit and rerun checks. Check branch, GitHub Latest and each board’s stable version separately.

Each distribution has one annotated Git tag and one identically titled Release. Use `vX.Y.Z` for stable releases and `vX.Y.Z-rc.N` or `vX.Y.Z-beta.N` for candidates. Increment patch for fixes, minor for compatible features and major for breaking changes.

Never move, replace or delete published tags or assets. Use a new version or candidate number for corrections.

Maintainers verify remote rules for `refs/tags/v*` and legacy `refs/tags/*-v*` that prevent updates and deletion. Documentation alone cannot change repository settings.

## Distribution and firmware identities

Record board ID, variant, product, original build commit, integration commit, toolchain, software development kit (SDK), runtime version, build number, byte count and SHA-256. Keep source-equivalence evidence when build and tag commits differ. Document isolated version overrides.

The historical candidate below illustrates the format only. Generate SHA-256 checksums from the actual stable assets. Never reuse candidate hashes.

For [v3.0.0-rc.5](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.5), `main` and `3.0` shared commit `e6ace9b23bd40b34720b815712c87080f1d06f10`. Only `VERSION` changed to `3.0.0-rc.5` in isolation. All ten boards used build 5. Built and host or CI verified. Hardware verification pending.

## Downloads

**Package all 10 boards for each full 3.0 stable release or candidate.** Run `python3 tools/build.py --list-boards` at the repository root. Of 11 IDs, `lckfb-esp32s3` is the standalone 2.x project. The same hardware uses `lckfb-szpi-esp32s3` in 3.0. Exclude sample manifests. Reconcile registry changes explicitly.

Append each suffix to `v<version>_<board-id>`. For multiple variants insert `_<variant>` after the board ID. The sole default variant may omit it. Expect **11 deliverables plus `v<version>_SHA256SUMS.txt`**. Count GitHub-generated source archives separately.

| Board ID | Suffix | Tool and write scope |
|---|---|---|
| `lckfb-szpi-esp32s3` | `_merged.bin` | esptool, full image at `0x0` |
| `m5stack-cores3-lite` | `_merged.bin` | esptool, full image at `0x0` |
| `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | `_merged.bin` | esptool, full image at `0x0` |
| `waveshare-esp32p4-touch-lcd-43c-v10` | `_merged.bin` | esptool, full image at `0x0`. Keep power on during the first coprocessor update. |
| `waveshare-esp32-c6-touch-amoled-1-8-v2` | `_merged.bin` | esptool, full image at `0x0` |
| `xmini-c3-v3` | `_merged.bin` | esptool, full image at `0x0` |
| `espressif-esp-mosaico-v3` | `_app.bin` and `.irisfw` | Choose the first for app-only writes or the second for compatible Vibe Mode updates |
| `lckfb-bk7258` | `_all-app.bin` | Vendor BKFIL at `0x0`, preserve radio calibration and factory data |
| `mgkfb-bk7258` | `_all-app.bin` | Vendor BKFIL at `0x0`, preserve radio calibration and factory data |
| `luckfox-pico-ultra-w` | `_usb.zip` | Windows USB first installation, no offset |

**The six ESP full images overwrite nonvolatile storage (NVS) in gaps.** Back up first and prepare to reconnect Wi-Fi and bind again. Internal app addresses describe the layout. For app-only development updates, read back the partition table and identify the running slot first.

**Never erase [Mosaico V3 (Chinese)](../boards/espressif-esp-mosaico-v3/README.md) or write from `0x0`.** Write the raw app only to `main_app 0x210000`, preserving the first 2 MiB and shared NVS at `0x200000`.

Unsigned IrisFW requires compatible Vibe Mode recovery ≥ 0.2.0 and updates both the partition-table sector at `0x8000` and the app. Choose one method.

**BK7258** requires the matching vendor image and tool. Never use esptool. `CP 0x11000` and `AP 0x165000` are internal offsets. Back up first and check the [board guide](../boards/README.en.md) for configuration and calibration retention.

**[Luckfox RV1106](../../boards/luckfox/pico-ultra-w/flash.en.md)** requires Ultra W eMMC, stock Buildroot 250607, 720×720 touch, MIS5001, ADB connectivity and system root certificates. Back up, extract on Windows and run `.\install.cmd check` online. Install only after it passes.

For existing XiaoTai installations use a complete update `.tar` from the same version. Avoid the first-install ZIP and its inner `app.tar`.

## Local firmware artifacts

Place acceptance files in `output/validation/<version>-candidate/<board-id>/` and logs in `.local/`. Keep native outputs, partition tables, receipts, manifests, symbols and verification records together. Restrict ELF, MAP and unstripped symbols to internal archives.

Remove credentials, device identifiers and machine paths from assets and logs. The [traditional packager](../../tools/package_validation_firmware.py) groups by product version and archives the previous directory in `.local/firmware-history/`.

With `--output`, specify a board subdirectory under the candidate directory and manage history yourself. See [building and packaging](../../CONTRIBUTING.en.md#building-and-packaging) for full-image support and shared ESP receipt limits.

Copy verified bytes to `public/` under the candidate directory, changing only public names. Retain originals and compare hashes. Keep internal validation ZIPs, separate over-the-air (OTA) packages and debug symbols out of public assets.

## Release gates and workflow

### Plan A package verification

Build each target in an authorized clean environment. Publishers reconcile the entire set. A single successful CI job cannot establish completeness.

Keep evidence for every step. A missing board, failed build, missing dependency, mismatched identity or verification failure blocks publication. Fix and rerun without substituting old artifacts.

1. **Identity.** Verify runtime versions and build numbers from artifacts. Scan every deliverable, extracted file, generated header, ELF, MAP and evidence file for zero occurrences of `3.0.0-dev`. Check signature status and target compatibility. Identify unsigned packages explicitly.
2. **Seven ESP apps.** Verify descriptors, chip, version and ELF digest. For six merged images compare offsets, original bytes, total length, `0xFF` padding, partition MD5 and applicable OTA initialization and checksums against this build’s `flasher_args.json`. Check the 4.3C updater at `0x10000` for this build’s C6 firmware.
3. **Mosaico pair.** Check the app write plan with `tools/firmware/app_only_flash.py`. Run `python3 tools/firmware/irisfw_package.py --read <file.irisfw>`. Verify table sector, app offset, size limits, component hashes and equality with the standalone application.
4. **Both BK boards.** Inspect disassembly for runtime identity. Verify each CRC16 block and compare payloads byte for byte with the same CP and AP builds. Check partitions and the 2,621,440-byte AP ceiling. Match the published hash to the vendor `all-app.bin`.
5. **RV1106.** Unpack the USB ZIP and inner archives. Check the installation manifest, file hashes, ARMv7 EABI5 hard-float architecture, runtime version, first-install scripts and dependencies.
6. **Complete set.** Check names and byte counts against the table. Reject missing, duplicate or extra assets. Generate the SHA-256 list and verify all 11 files from `public/`. The rc.5 filename illustrates the format only. Substitute the manifest for the version under test and expect `OK` for each file.

```bash
shasum -a 256 -c v3.0.0-rc.5_SHA256SUMS.txt
```

### Publication and readback

Use the [bilingual template](../../.github/release_notes_template.md) and [release notes rules](../../CONTRIBUTING.en.md#release-notes-template). Include photos, bilingual model names, variants, exact links, write instructions, risks and validation scope. Compare against the same board and variant.

For supported internal packages use `python3 tools/release_firmware.py --package <ZIP> --notes-file <notes>`. Add `--merged <BIN>` for complete ESP packages. `notes_validated: true` confirms structure only. Discard legacy board-specific tags and titles. Publishers verify all ten boards and both languages.

- With host and build checks complete but hardware-in-the-loop (HIL) tests pending, keep `BUILD_VERIFIED_HIL_PENDING`. Use a draft or Pre-release. Preserve Latest and the stable index.
- Record hardware results per board, variant and exact hash. Stable assets need hardware acceptance and a matching stable identity. Rebuilding or changing embedded versions requires retesting. Renaming a candidate cannot qualify it.
- Read back the tag commit, matching title, channel, publication date, bilingual notes and asset set. Compare `uploaded` state, byte counts and `sha256:<value>` in `digest`. Retry pending digests and stop on mismatches. Download and rehash publicly before switching stable links.

## Stable publication and index sync

The [stable validator](../../tools/firmware/download_index.py) accepts only registered stable `vX.Y.Z` full BIN assets (`merged` or `all-app`). It compares numeric versions per board and variant and preserves newer links and history. Keep the legacy M5 `_ili9342c` suffix.

The ten-board candidate and checksum list fall outside this workflow.

1. From current `main` verify that the annotated tag commit is reachable from `origin/main`. Use authorized Git, `gh` and `curl`. Both languages in the draft must give each URL, `X.Y.Z+build.N` identity, size and SHA-256.
2. The [publication workflow](../../.github/workflows/release-download-index.yml) checks out `main` and verifies stable status. For qualifying releases it prepares `docs/download-index-vX.Y.Z`. Open the index PR from the summary. Ensure PRs targeting `main` carry `release`.
3. Only when authorized to publish a stable draft, run `python3 tools/release_firmware.py --publish-draft vX.Y.Z`. After publication use `--sync-download-index vX.Y.Z` to sync or `--check-download-index vX.Y.Z` to inspect. The event alone cannot establish stable status.
4. Review both indexes, public files and board records. Recheck links and hashes after merge. Verify format compatibility before adding new asset types. Preserve existing stable links meanwhile.

## Platform OTA files

Use an ESP application BIN or a BK7258 vendor dual-core archive for the OTA platform. Where applicable use `<board-id>-<version>+build.<N>-ota.bin` with size and SHA-256 from the validation manifest. Check [OTA protocol and scope](../../CONTRIBUTING.en.md#ota-check-response) first.

## Historical archive

Dates below refer to source history. Document when and why retrospective tags were added without backdating them. Old board-specific Release links have expired. Reproduce using original build commits and hashes.

| Tag | Source date | Commit | Meaning |
|---|---|---|---|
| `v1.0.0` | 2026-11-06 | `01841cb8d0dee54e1d302e3b8ee92e66905a7903` | Five-board features and sound-recognition integration. Retrospective source milestone |
| `v1.1.0` | 2026-11-11 | `0540ad0fe9c6166625220147ba8d0d822c5c1b77` | Unified five-board media buffering and four-viewer talkback. Retrospective source milestone |
| `v1.2.0-beta.1` | 2026-11-21 | `1e9f0811f251c8d9fdab7b910ba2c74bc7596ec1` | PLC/FEC, SDK, serial recovery and lifecycle fixes |
| `v1.2.0-beta.2` | 2026-11-23 | `4dc2f93d278d0fcb39be9bc7f7bbfe651f000a55` | Five boards rebuilt with TiRTC 2.6.3, hardware acceptance pending |
| `v1.2.0-beta.3` | 2026-11-23 | `6b6a9d607f1f2bb181298ac32f068e011261bff6` | AI short-packet and concurrent admission fixes, shared maintenance console, hardware acceptance pending |
| `v1.2.0` | 2026-11-23 | `3db47969be8bd17bce5068a10fc4bbd65d51505f` | Stable distribution with AI talkback pause restoration and playback buffering changes, same source for five boards |

The first two releases retain original image identities. Only ILI9342C was archived for M5. `v1.1.0` reused build.48 and remains a pre-release due to a known LCKFB S3 build.68 issue. The three `v1.2.0-beta.N` tags preserve source history.

The table records reused beta.1 identities. From beta.2 the five boards shared base version `1.2.0` with independent legacy build counters.

| Board / variant | Reused embedded firmware identity |
|---|---|
| LCKFB BK7258 | `1.0.2+build.99` |
| MGKFB BK7258 | `1.0.3+build.49` |
| LCKFB ESP32-S3 | `1.1.0+build.82` |
| Waveshare ESP32-P4 | `1.1.0+build.48` |
| M5 ILI9342C | `1.1.0+build.91` |
