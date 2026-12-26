# Contributing to XiaoTai

[Quick start](README.en.md) · [Architecture and development](ARCHITECTURE.en.md) · [Contributing](CONTRIBUTING.en.md) · [All documentation](docs/README.en.md)

[中文](CONTRIBUTING.md) · [English](CONTRIBUTING.en.md)

Contributions may fix defects, improve tests, add boards, or support new chip platforms. Before editing, identify whether the change belongs to the product, platform, board, or firmware composition layer. Keep reusable logic out of individual board projects.

The 3.0 architecture, request flow, issue triage, and human/AI split are in [docs/collaboration.md](docs/collaboration.md) (Chinese). Development rules are in [AGENTS.md](AGENTS.md).

ESP32-S3 and ESP32-P4 projects use **ESP-IDF v6.1.1**, commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`. Run `. tools/activate_esp_idf.sh` from the repository root before building, then check `idf.py --version`. The application components pin the same SDK version.

Historical third-party SDK compiler versions are recorded in their manifests.

## Branch, PR, and release workflow

During 3.0 development the default branch is `3.0`. Start daily work on a short-lived
branch from the latest `3.0` and open a pull request (PR) targeting `3.0`.
`2.1` is the maintenance branch for the current stable series. Urgent `2.1` fixes start
from the latest `2.1` and target `2.1`; cherry-pick them to `3.0` when needed.
`main` holds released stable versions only. Maintainers update it at release time.
Do not open ordinary PRs against `main`. Version numbers appear only on tags as `x.y.z`;
the current stable release is `v2.1.6`. Do not create or use `develop` for development
or integration. Keep each PR focused on one feature, fix, or complete business slice.

Use `feat/<topic>` for features, `fix/<topic>` for fixes, `docs/<topic>` for documentation,
and `chore/<topic>` for maintenance. Inspect uncommitted changes, remote branches,
and open PRs before starting, and preserve existing work. Contributors with repository
write access can start from a clean working tree with:

```bash
git fetch origin
git switch -c feat/your-topic origin/3.0
```

External contributors first fork the repository, configure this repository as
`upstream`, create a short-lived branch from the latest `upstream/3.0`, push to
their fork, and open a PR targeting this repository's `3.0`. Emergency `2.1` fixes
start from `upstream/2.1` instead.

1. Develop and test locally: follow [Testing requirements](#testing-requirements)
   for red-green regression coverage and run `bash tools/check.sh`,
   `python3 tools/check_3_0_boundaries.py`, and `python3 tools/build.py --validate`.
   Complete firmware builds and hardware validation for the affected scope.
   For documentation changes, describe coverage from existing checks.
2. Open a PR: fill in the template with the module, interface or protected-path changes,
   validation status, linked issue, test evidence, and pending validation.
   Push to your branch, not directly to `3.0`, `2.1`, or `main`. Cross-layer interface or rule changes
   go in a separate interface PR first, with an ADR when needed.
3. Review and CI: resolve review discussions and ensure required checks pass on the
   latest PR commit. Ordinary directories are reviewed by the maintainer team.
   Framework, interface, and rule paths need project-owner approval. Only the project
   owner merges. Delete the short-lived remote branch after merging and start the next
   task from the latest `3.0`.
4. Validate after merging: record the actual merged commit on the target branch and
   rerun the full checks on it. For firmware changes, validate the corresponding builds
   and hardware images. PR branch results do not replace validation of the merged commit.
5. Release: after validation, select the unified distribution version and board firmware identities following
   [Firmware versions and releases](#firmware-versions-and-releases), create version
   tags and GitHub Releases at the validated commit, and retain artifacts, hashes, and
   bilingual notes. Documentation changes alone do not bump firmware versions.
   Keep images pending stable release until hardware validation is complete;
   beta pre-releases for testing may follow the conditions below.
   The current stable release is `v2.1.6`. The next `2.1` fix will be `v2.1.7`.

AI tools must read `AGENTS.md` first. Do not change rules, check scripts, or thresholds
just to make a check pass. Use only these validation states: host or CI verified,
built, hardware-verified, or pending hardware verification.
See [docs/collaboration.md](docs/collaboration.md) for the full process.

### Merging 3.0 back to main

The `2.1` maintenance branch already exists. After the 3.0 feature freeze, tag
`v3.0.0-rc.N` and run full regression, including hardware checks on key boards.
Then open a `3.0` to `main` PR for a maintainer to merge. `main` has not diverged,
so the merge is equivalent to a fast-forward. After tagging `v3.0.0` on `main`,
switch the default branch back to `main`. Later `2.1` fixes stay on `2.1` and are
cherry-picked to the trunk.

If a historical `develop` exists, inspect its unique commits and dependencies first.
If integration is needed, create a branch from the current trunk, test, and open a PR.
Handle archival or deletion separately; adopting this workflow does not automatically delete history.

### GitHub settings and acceptance

Documentation does not change GitHub settings. Administrators must configure and verify
these settings in this repository:

- During 3.0 development the default branch is `3.0`, with Squash merging only and automatic deletion of short-lived branches after merging.
- Require PRs, resolved discussions, linear history, and an up-to-date branch for `3.0` and `2.1`;
  prohibit force pushes and deletion.
- Require this repository's actual CI job names, with GitHub Actions as the source.
  Host checks run `bash tools/check.sh`. Independent gates also include `boundaries`,
  `validate`, `secrets`, `coverage`, `contract`, and `firmware-layout`.
  Do not copy job names from other repositories.
- Default Actions permissions to read-only and disable permission to create and approve
  PRs. Grant write permissions individually to release jobs as needed.
- Protect unified `refs/tags/v*` and historical `refs/tags/*-v*` against updates and deletion.
- Use a small PR to verify that failing checks block merging, passing checks permit
  Squash merging, and the branch is deleted afterward. Verify merged-commit validation
  and the production release entry point. Mark incomplete acceptance checks as pending.

## Prepare the environment

1. Read [Architecture and development](ARCHITECTURE.en.md) for directory boundaries and media lifecycles.
2. Open the target guide from the [Board directory](docs/boards/README.en.md) and install its pinned SDK and compiler.
3. Run `python3 tools/build.py --list-boards` to confirm the board ID, its unique repository identifier.
4. Run `python3 tools/build.py --board <board-id> --dry-run` to check the project and native command.

ESP-IDF and Beken use separate SDK projects and toolchains. Do not merge their build files merely to unify commands. Do not commit local toolchains, build directories, device keys, or Wi-Fi credentials.

Build with `python3 tools/build.py --board <board-id>`. Versions, artifact paths, packaging, and GitHub releases follow [Firmware versions and releases](#firmware-versions-and-releases).

## Rule index

Each rule is maintained at the authoritative location below; other documents link to it. Historical experiments, release notes, and conversations are evidence for their specific context. Update checks when changing rules, and do not treat historical parameters as current requirements.

| Scope | Authority | Existing checks |
|---|---|---|
| Agent operations and when to read detailed rules | Root `AGENTS.md`; board-level files add only board-specific requirements | Agent execution; documentation and test-entry checks |
| Product, platform, board, driver, and firmware boundaries | [Architecture](ARCHITECTURE.en.md#directory-guide) | `test_repository_layout.py` |
| Public model names, permanent board IDs, project directories, and chips | `boards/<vendor>/<board>/board.json` | `tools/build.py --validate`, `test_board_registry.py` |
| Development workflow, versions, release names, and delivery checks | This document and the [unified release policy](docs/development/release-policy.en.md) | `test_firmware_versions.py`, `test_boot_identity.py`, `test_validation_packaging.py`, `test_esp_merged_firmware.py`; verify GitHub titles before and after publishing |
| SDK, compiler, ABI, native artifacts, and flash layout | Target board guide, native build scripts, and dependency manifests | Native builds and board contract checks |
| Product state, interaction, room refresh, and media parameters | [Requirements (Chinese)](docs/product/PRODUCT_REQUIREMENTS.md), [Interaction profiles (Chinese)](docs/product/PRODUCT_INTERACTION_PROFILES.md), [Media contract (Chinese)](docs/product/MEDIA_CONTRACT.md) | Product public-interface and platform regression tests |
| Documentation, translation scope, and internal retention | [Documentation requirements](#documentation-requirements), [Translation checks](#translation-and-synchronization-checks) | Layout/link checks; manual bilingual review |
| Third-party sources and bundled licenses | [Licensing and provenance](docs/licensing.en.md), [third-party checklist](THIRD_PARTY.en.md), and bundled licenses | Source and path checks; CI `dco` and `third-party` |
| Test layers, coverage, and hardware evidence | [Testing](tests/README.en.md) | `bash tools/check.sh`; target-board HIL |

Board IDs use lowercase hyphenated names and are permanent build and package identifiers. Public model names help users match hardware. Keep native CMake project and BIN/ELF names, such as `lckfb_esp32s3_xiaotai.bin`; do not rename them just to match the board ID.

Register new names first; changes to existing names and paths require a migration.

### Unified check workflow

An unscoped request to “检查” (check) or run a unified check covers the whole project against this document's rule index. A scoped request covers that scope and affected shared code, documentation, and dependencies.

Use current authoritative documents. Historical records provide evidence, not a separate set of requirements inferred from old conversations or build settings.

1. Read root and applicable board `AGENTS.md` files. Cover directory and board identity, development and tests, SDK/build entry points, interaction/media contracts, documentation/translation, releases, and third-party materials.
2. Run `bash tools/check.sh`. Manually review what automation does not cover: bilingual content/navigation, internal-material placement, hardware evidence grades, release validation scope, and outstanding third-party permissions.
3. Record each category as passed, issues found, pending verification, or not applicable, with file references, command results, or validation records. Run builds, HIL, and online Release checks as required by the task and available conditions. Explain omissions; host tests and historical results cannot replace acceptance of the current artifact.
4. Report evidenced issues, impact, and recommendations first. Checking alone does not trigger all-board rebuilds, flashing, publication, pushes, or deletion. Apply changes within existing authorization and keep unsupported conclusions pending.

## Choose the development path

Use the diagram to identify the correct layer, then follow the detailed workflow.

```mermaid
flowchart TB
    A["Change XiaoTai"] --> B{"Product behavior or session rules change?"}
    B -- "Yes" --> C["Edit product/<br/>Add product logic and business tests"]
    B -- "No" --> D{"Chip or SDK already supported?"}
    D -- "No" --> E["Follow the new-platform workflow<br/>Create an independent SDK project and adapter"]
    D -- "Yes" --> F{"Board already registered?"}
    F -- "No" --> G["Follow the new-board workflow<br/>Register board.json and hardware evidence"]
    F -- "Yes" --> H["Edit the board, driver, or firmware composition"]
    C --> I["Update documentation and complete layered testing"]
    E --> I
    G --> I
    H --> I
```

For a supported board, start with its guide and firmware project. Product behavior belongs in `product/`, shared platform capabilities in `platforms/`, and GPIO, buses, clocks, and power sequencing in board code.

For a new board using a supported chip, follow [Adding a board](#adding-a-board). Create `boards/<vendor>/<board>/board.json` and provide the board guide, hardware sources, and validation plan.

For a new chip or SDK, follow [Adding a chip platform](#adding-a-chip-platform). First create an independent firmware project that builds natively, then connect it to the product layer through stable C interfaces.

## Adding a board

Use this workflow when the chip and SDK are supported but the exact model or printed circuit board (PCB) revision is not.

Prepare the full sales model, PCB revision, front and back photos, schematics, key components, pins, and power sequencing. Identify Flash, PSRAM, partitions, flashing tools, SDK, TiRTC SDK, and intended capabilities. Mark missing facts as `unknown` and resolve them through device IDs, probes, or measurements.

Do not infer them from a similar-looking board or the same chip.

1. Create `boards/<vendor>/<board>/board.json` with a permanent unique board ID.
2. Create Hardware IR or a probe report, preserving sources and evidence grades for hardware facts.
3. Implement the board adapter. GPIO, buses, DMA, clocks, and power sequencing must not enter product business logic.
4. Write a self-contained guide covering specifications, dependencies, building, flashing, first use, tests, and troubleshooting.
5. Run manifest validation, host tests, and a full target firmware build, then hardware-in-the-loop (HIL) tests.
6. Record board ID, PCB revision, source commit, SDK/TiRTC versions, and SHA-256 checksums in the release package.

## Adding a chip platform

A new chip is not supported by copying the nearest firmware project and changing its target. Establish a platform boundary first:

1. Pin the SDK, toolchain, linker script, startup method, partitions, and TiRTC application binary interface (ABI) version.
2. Create `platforms/<sdk>/` with task, time, network, storage, media, and logging interfaces.
3. Create an independent `firmware/<sdk>/...` project that builds with vendor tooling.
4. Validate startup, serial output, memory, and networking in a minimal project before integrating the product layer and first board.
5. Integrate capability reporting, logical stream IDs, codecs, and session arbitration, with host contract tests.
6. Add the platform to manifest checks and the build matrix; complete full builds, crash symbolization, weak-network tests, and hardware validation.

Extract common drivers only after reusing the platform on at least two boards with the same chip, to avoid premature abstractions based on one board.

## Manual and AI-assisted development

Proceed through source review, minimal probes, board adaptation, platform media, product behavior, full build, and hardware validation. For media issues, first record direction, stream ID, codec, sample rate, frame counts, SDK return codes, and session generation.

Do not hide lifecycle defects with larger stacks or unlimited retries.

For AI-assisted work, supply the repository path, board ID, schematics or board support package (BSP), SDK and TiRTC versions, target feature, logs, serial/flashing permissions, and partitions or data that must remain unchanged. Reports must distinguish code checks, full builds, and hardware validation.

List unknowns instead of guessing.

The root `AGENTS.md` governs AI development tools. Before changing board structure, interaction flows, or room assignment, read the architecture and product documents it specifies.
Issue triage, ownership, and validation states are in [docs/collaboration.md](docs/collaboration.md) (Chinese).

## Product and media changes

Before editing, review [Development pitfalls and regressions](docs/development/pitfalls.en.md), especially UI action-ID separation, top-layer prompts, AI burst queues, and playback drain conditions.

Before changing UI, buttons, voice control, or user flows, read [Interaction profiles (Chinese)](docs/product/PRODUCT_INTERACTION_PROFILES.md) and `product/interaction/README.md`. Adapters emit intents; the product runtime owns business state.

Changes to audio formats, video resolution, frame rate, bitrate, stream IDs, or acoustic echo cancellation (AEC) paths must update the [Media contract (Chinese)](docs/product/MEDIA_CONTRACT.md), capability reports, and tests together.

Room-assignment triggers follow the [Room refresh rules (Chinese)](docs/product/PRODUCT_INTERACTION_PROFILES.md#64-房间分配刷新). MQTT notifications and explicit user entry are the only refresh intents.

## Shared implementations and cross-board regression

Before changing shared drivers or SDK patches in `firmware/beken/app`, `port/beken`, `hal/beken`, or `platforms/beken/tools/patches`, identify the boards that link them and affected features. This includes MGKFB and LCKFB BK7258. Patches added for one board also reach the other through shared build scripts.

- Keep pins, polarity, power sequencing, and component differences in board adapters. Select feature differences explicitly through variants; do not infer them from board names in shared media code or make one board's limits global defaults.
- Commit directory moves, interface extraction, and behavior fixes separately. Preserve parameters, formats, and lifecycles during migration; demonstrate this with existing tests and builds before changing functionality.
- Shared audio, session handover, storage compatibility, and network patches require native builds on all affected boards. Record each new firmware identity and hardware result; one board's pass does not validate another.
- On hardware, test directly affected features first, then other features sharing their resources. A ringtone handover change also requires audio start/stop checks for AI, H5, device calls, and room PTT. Keep untested boards pending and do not replace their stable release assets.

Full LCKFB BK7258 hardware acceptance steps are in [Hardware acceptance (Chinese)](docs/boards/lckfb-bk7258/HARDWARE_ACCEPTANCE.md#一次完整验收).

### Firmware log levels

The default application log level for all five boards is INFO. Log startup readiness, user action outcomes and business transitions such as binding, connections, calls and room membership once per transition at INFO.
Use ERROR when a failure prevents startup or an operation from completing. Identify the failed step and error code. Use WARN for recoverable errors, degraded features and dropped operations. Report the first failure promptly and rate-limit repeated frame or retry failures while retaining counts.
Use DEBUG for diagnostic details such as periodic performance statistics, frame rates, queue depths and stage timings. Keep state sampling and failure counters independent of log visibility.

## Tool directories

See the [tool index (in Chinese)](tools/README.md) for the top-level scripts and when to use them.

- Use `tools/build.py` for builds and `tools/package_validation_firmware.py` for packages.
  Shared board selection, build numbering, and image verification live in `tools/firmware/`.
- Keep reusable diagnostics in `tools/diagnostics/`. Document the input, how to interpret
  the results, and validate the diagnostic rules against representative samples.
  Add regression coverage for recurring failures under `tools/tests/`.
- Store one-off scripts, serial logs, and captures under the repository's
  `.local/diagnostics/` directory.

## Testing requirements

Use test-driven development for behavior changes: add a test that reproduces the target behavior or defect, confirm it fails before the change, implement the change, and run all checks. Prefer public interfaces in `product/include/` for business tests.

Platform-internal tests supplement drivers, concurrent shutdown, SDK callbacks, and conditional compilation; they do not replace business-interface tests. See [Testing](tests/README.en.md) for layers, coverage thresholds, and hardware matrices.

After board, project layout, or build-dispatch changes, run at least:

```bash
python3 tools/build.py --validate
python3 -m unittest discover -s tools/tests -v
```

Before committing, run the full repository check:

```bash
bash tools/check.sh
```

Firmware changes also require a full native SDK build. Driver, media, or product behavior changes require HIL, recording firmware identity, board revision, test direction, and results.

Local automated reports go in untracked `tests/.local/`. Lasting test rules belong in `tests/` or `tools/tests/`. Public documentation describes current capabilities and reproducible steps, not interim conversations.

## Documentation requirements

Each officially supported board needs a standalone guide, ordered as: flashing, first use, specifications, media parameters, environment and dependencies, hardware sources, development directories, building, tests, troubleshooting, validation status, and limitations.

First-use steps must state who uses a phone or computer, when setup or binding begins, where to enter information, what success looks like, and how to recover from failure.

`board.json` defines board IDs and build entry points. Hardware IR or probe reports establish GPIO, bus, and device facts. Public references use official sources only. Downloaded SDKs, schematics, and vendor examples belong in ignored `.tools/` or `.references/` and must not become undocumented source dependencies.

Public guides explain current use and development, not completed migrations or incident timelines. Every `.local/` directory is local only and must not be committed.

Chinese prose should be natural and direct, with one subject per paragraph and unavoidable abbreviations explained on first use. Review the Chinese first, then produce English with the same structure and factual sources.

### Public documentation and translation scope

Public documentation serves first-time users and developers. Technical prose should be concise, accurate, and actionable. Check Chinese facts, steps, and reasoning before translation.

The root README prioritizes purpose, board selection, downloads, and first use; board and development guides hold details without repeating parameters, internal diagnostics, or historical processes.

Maintain English for the following scope, rather than translating every file. Root `README.md` already has `README.en.md`; the following 18 Chinese sources are also in scope. Inclusion in this list does not itself indicate translation completion.

| Category | Chinese source |
|---|---|
| Architecture | `ARCHITECTURE.md` |
| Contributing | `CONTRIBUTING.md` |
| Third-party information | `THIRD_PARTY.md` |
| Licensing and provenance | `docs/licensing.md` |
| Documentation index | `docs/README.md` |
| Firmware downloads | `docs/downloads.md` |
| Glossary | `docs/glossary.md` |
| Board overview | `docs/boards/README.md` |
| LCKFB ESP32-S3 | `docs/boards/lckfb-esp32s3/README.md` |
| LCKFB BK7258 | `docs/boards/lckfb-bk7258/README.md` |
| Waveshare ESP32-P4 | `docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md` |
| M5Stack CoreS3-Lite | `docs/boards/m5stack-cores3-lite/README.md` |
| MGKFB BK7258 | `docs/boards/mgkfb-bk7258/README.md` |
| ESP32 and BK7258 serial commands | `docs/development/SERIAL_COMMANDS.md` |
| BK7258 Opus packet loss concealment | `docs/development/bk-opus-plc.md` |
| Development pitfalls | `docs/development/pitfalls.md` |
| Unified release policy | `docs/development/release-policy.md` |
| Testing guide | `tests/README.md` |

For `pitfalls.md`, separate integration timelines and old build records before translating lasting guidance. Translate `tests/README.md` as the contributor testing workflow, but not individual results or historical regressions. Place English files beside their Chinese sources as `<name>.en.md`, with language links.

Preserve commands, board IDs, versions, addresses, and parameters. Keep links to untranslated targets at their original addresses and label their language; never invent English targets.

### Translation and synchronization checks

Chinese is the translation source. Review facts, steps, wording, and scope before translating; correct Chinese issues first. Keep both languages synchronized when content changes so English does not retain obsolete parameters or conclusions.

- Preserve heading levels, technical meaning, limitations, and evidence grades. Pending validation or historical records must not become current guarantees. Use natural, concise technical English and follow existing paragraph-length limits.
- Preserve executable commands, protocol fields, board IDs, versions, hashes, addresses, and parameters. Explanatory placeholders and comments may be translated; actual input values, log text, and prescribed release names remain unchanged.
- Provide language switches in both versions. English navigation prefers existing English pages and matching section anchors. Keep original links to untranslated materials and label their language. Download and official-source URLs remain consistent.
- Before committing, compare paired headings, commands, parameters, and sources; check local links, anchors, language switches, and translation scope, then run `bash tools/check.sh`. Report translation completion separately from technical validation limits.

### Internal materials and retention

- `docs/product/` contains internal product design and implementation specifications. Do not translate it or list it in public navigation. Put user-facing features and limits in the root README and board guides; development-contract references may remain.
- Do not translate internal testing, integration, performance experiments, historical releases, or regression timelines. Do not bulk-translate third-party originals, bundled SDK docs, version identity files, or legacy module notes.
- Short board and firmware READMEs remain code-location guides and links to full guides; do not duplicate full usage translations.
- Temporary logs, one-off debugging notes, and local reports go in ignored `.local/`, not public documentation directories.
- Keep release validation, firmware hashes, hardware sources, key design evidence, and required licensing records in version control. Clearly mark archived material; being outside translation scope is not a reason to delete it or retain it only locally.

These rules do not require bulk moves or deletions. Check references, build dependencies, and evidence uses before reorganizing tracked files. Ignore rules do not untrack existing files. Update this list when adding public documents or changing translation scope.

## Firmware versions and releases

Public distribution follows the [unified version and BIN policy](docs/development/release-policy.en.md), which defines public naming. The sections below describe native build identities and internal validation packages. This migration does not rebuild firmware; distribution and embedded versions are recorded separately.

### Versions and names

Both the device profile and OTA check use the web flasher catalog slug defined as a fixed `XIAOTAI_BOARD_MODEL` in each board’s CMake configuration. The board `id` identifies builds and filenames. Profiles place `board_model` and `chip_model` under `hardware`. The OTA check places both at the top level. Both requests also send top-level `firmware_family` (`xiaotai`), three-part `firmware_version`, and integer `build_number`. The server compares semantic versions first and build numbers second. Native ESP builds without an allocated number omit that field. Packaging requires an allocated number.

Build XiaoTai 1.x ESP32 firmware from its corresponding maintenance source with ESP-IDF 5.5.x. Build XiaoTai 2.0.0 with ESP-IDF 6.1.1. Packaging checks the IDF version embedded in the application BIN.

The release owner assigns `major.minor.patch`; builds, failures, and retries do not change it. ESP-IDF reads `PROJECT_VER`; BK7258 reads the project `VERSION.md`. Starting with XiaoTai 2.0.0, all five boards, including both BK7258 boards, use the same product version.

BK, LCKFB ESP32-S3, Waveshare ESP32-P4, and M5 maintain independent `BUILD_NUMBER` values, producing identities such as `1.0.1+build.N`.

BK native scripts increment the counter; S3/P4 use `tools/build.py` before actual compilation, and native CMake reconfiguration reuses that number. Failed builds consume a number and retries increment it; queries, validation, dry runs, and packaging do not.

This is build identity, not a product-version change. Each board counts independently. S3/P4 started at 1 when enabled; BK retained its previous counter. Read the number from the actual artifact; never guess.

Public tags, titles, and BIN filenames follow the [unified release policy](docs/development/release-policy.en.md).
Use one Release per distribution version, its tag as the title, and one complete BIN per supported board/variant.
Record distribution and embedded versions separately; never overwrite published tags or assets.
Internal validation packages retain `<board-id>-<product-version>+build.<build-number>-validation.zip`; do not upload them as public firmware assets.

### ESP32 split files and merged images

Keep split images, ELF, `MANIFEST.json`, and `SHA256SUMS` in internal validation packages.
Public downloads contain only complete raw BINs; flash ESP images at `0x0`. The unified policy defines filenames and the board list.
Use native flash manifests for file counts and addresses; include P4 OTA initialization data and never substitute an S3 layout.

Generate the merged BIN with `esptool merge_bin` using original images and `flasher_args.json` from the same validated ZIP. Do not rebuild or increment the build number. Include every listed flash file; do not apply S3 layout to P4 or omit P4 OTA initialization data.

Verify original bytes, addresses, total length, and `0xFF` padding segment by segment. Validate again with release-tool `--merged`; never overwrite the same name with different contents.

Merged BINs are intended for first flashing and write gaps between images, including NVS on the currently released ESP32 boards. Download pages and release notes must state that Wi-Fi, binding, and other persistent settings are overwritten.

Maintainers retaining configuration use native split files from the internal validation package without full-chip erase after checking partition and configuration compatibility. Successful generation and validation do not prove browser flashing or hardware startup; record same-build hardware validation separately.

### Building and packaging

Use only `tools/build.py` for cross-platform dispatch. A native build selects one board and one variant. `--all` runs boards sequentially; it does not combine boards into one firmware. `--release` selects native release configuration but does not assign a product version or guarantee uniform SDK output directories.

Native SDK commands remain for board-level debugging and flashing; do not add a second cross-platform dispatcher.

Check the target guide and native scripts first, then run:

```bash
bash tools/check.sh
python3 tools/build.py --board <board-id> --release
python3 tools/package_validation_firmware.py --board <board-id>
python3 tools/release_firmware.py --package <actual-package-path>
```

The packager currently supports only `lckfb-esp32s3`, `lckfb-bk7258`, and `mgkfb-bk7258`. For other boards, [build and write only the application](tools/README.md#打包命令不支持的板) (in Chinese).

BK7258 packaging also requires `--beken-build-profile release`; otherwise the tool checks the development configuration. ESP-IDF uses native `build/`; BK uses `build/bk7258/<project>/`, with flash files in `package/`.

Development, release, and feature configurations share one project output directory, without display/audio suffixes. `build_identity.json` identifies the current configuration.

`tools/package_validation_firmware.py` is the unified packager and
defaults to `output/validation/<product-version>-candidate/<board-id>/`.
Pass `--output` for an explicit destination under the
[local artifact policy](docs/development/release-policy.en.md#local-firmware-artifacts).

Build and package the same variant. Omitting `--variant` selects the manifest default. BK selects configuration through SDK `CONFIG_SUBTITUTE_FILE` and retains official native project names and layout.

The packager checks both configuration and variant; rebuild on mismatch rather than assembling old images from another directory.

ESP32 packaging uses esptool from the current Python, or loads the matching local ESP-IDF environment when the module is missing. The unified packager outputs ZIP, merged BIN, and checksums covering both. To add a merged image to an existing ZIP:

```bash
python3 tools/merge_esp_firmware.py --package <existing-package-path> --output <export-directory>
python3 tools/release_firmware.py --package <exported-ZIP> --merged <exported-merged-BIN>
```

This preserves the internal validation ZIP bytes. Copy only the complete BIN to its unified public name,
verify that its hash is unchanged, and record checksums in the release body. Do not upload ZIPs or split packages.

### Beta pre-releases and stable releases

Branch from current `main`, merge through PR review, CI and Squash, and verify the integrated commit before building candidates.
Use unified `v<version>-beta.<sequence>` tags, mark pre-release, and do not mark Latest.
Retain `BUILD_VERIFIED_HIL_PENDING`; bilingual notes list sources, per-board hashes, known issues and pending scenarios.
Hardware acceptance applies to exact BIN bytes. Promote accepted bytes to stable; rebuilding requires fresh validation.
Fixes get a new beta sequence without overwriting assets. See the [unified policy](docs/development/release-policy.en.md)
for historical archive exceptions and stable-release requirements. Use maintenance branches only for older stable series.

### Release notes template

Use the [bilingual release notes template](.github/release_notes_template.md) for every release, Chinese first and English second. Keep this order: Overview, Added, Changed, Fixed, Known issues, Validation, Downloads and upgrade.

This is a project workflow convention. GitHub does not automatically apply this template to Release bodies.

Before publication, run `tools/release_firmware.py --package <ZIP> --notes-file <bilingual-notes>`; add `--merged <BIN>` for an ESP merged image. Missing, misordered or empty sections and unfilled placeholders are rejected. Success reports `notes_validated: true`.

Without notes, the tool checks artifacts only and reports `notes_validated: false`. Structural checks cannot establish translation accuracy or factual claims; review those separately.

- Review actual differences from an explicit baseline for the same board and variant. Do not substitute commit titles, work logs, or test checklists for release notes.
- Added explains new user capabilities; Changed explains previous and new behavior and upgrade impact; Fixed states the trigger, previous failure, and resulting behavior.
- Retain applicable earlier known issues and outstanding work. Use “无 / None” for an empty category.
- Include only changes applicable to the board. Never describe plans, unverified outcomes, or known SDK problems as resolved.
- Verify Chinese facts before translating. Versions, parameters, scope, limitations, and evidence levels must match. Keep the prescribed release title format.
- Put validation and flashing details after changes. Distinguish user feedback, automated results, and measured hardware evidence; state configuration and compatibility effects.
- Remove placeholders before publication, then read back both languages, release flags, and assets. Generated commit lists are input material, not a substitute for the release body.

### Maintaining download links

[Firmware downloads](docs/downloads.en.md) is the unified index for per-board stable firmware and historical versions. Root README, board directory, and guides link to `docs/downloads.md#<board-id>` rather than duplicating versions or versioned URLs. Use full board names for section headings and explicit HTML anchors for board IDs.

List only the supported ILI9342C variant for M5; MGKFB uses one firmware entry.

Follow the [stable publication workflow](docs/development/release-policy.en.md#stable-publication-and-index-sync).
After checking the public BINs, the release workflow prepares both language updates on one branch.
Open the PR from the run summary, or publish through the CLI to open the PR in the same command.

Each board keeps its highest stable version, and older stable releases stay archived.
The index PR goes through main's required CI and review.

Each release adds board validation records with exact versions, hashes, and scope. Do not replace fixed historical links with current-version links. Update guides and product docs when features, buttons, flashing methods, or limitations change; a new build alone does not require bulk README version changes.

Old versions in screenshots are examples; update screenshots when UI or actions change. Documentation and releases are separate deliverables, with commits and pushes following existing authorization.

### Release completion criteria

1. Before upload, list board ID, product version, tag, title, asset names, and source commit; compare each against the unified naming policy and actual artifacts. Read online metadata before replacing an existing Release.
2. Check BIN/ELF, manifest, and actual flashed-file identities and SHA-256. State original paths, versions, and full hashes; label exported packages as copies.
3. Describe additions, changes, and this image's hardware results. Old board bring-up cannot replace acceptance of the exact artifact. Keep untested packages as `BUILD_VERIFIED_HIL_PENDING`; publish them only under the beta pre-release rules.
4. Follow the [unified release policy](docs/development/release-policy.en.md#release-gates-and-workflow)
   to read back the GitHub title, tag, publication status, and assets. Compare remote asset byte counts and
   SHA-256 digests with the local manifest and confirm that public links are reachable.

`tools/release_firmware.py` verifies internal package sizes, SHA-256, and release-note structure.
Its legacy board tag/title output is not public naming; check public names against the unified policy.
The `--package` mode reads local artifacts. Separate commands handle stable publication and index synchronization.

CI covers naming for all five boards and rejection of invalid artifacts. The tool permits inspecting HIL-pending packages, so a generated plan or passing `tools/check.sh` does not complete release acceptance. The selected channel’s build, HIL or beta-label requirements and remote checks still apply.

## Licensing and sign-off

Every commit needs a `Signed-off-by` line. Use `git commit -s`. See [Licensing and provenance](docs/licensing.en.md).
When bringing in third-party code, fonts, models, or media, record the source as that document requires and update the [third-party list](THIRD_PARTY.en.md).

## Before committing

- Behavior changes and defect fixes have regression tests that fail before and pass after the implementation change.
- Changes without new tests explain why and identify existing coverage.
- Each build selects one board and one explicit variant.
- Board manifests are not treated as hardware proof.
- No build artifacts, toolchains, keys, Wi-Fi configuration, or local reports are committed.
- Static checks, unit tests, and relevant firmware builds pass.
- Hardware conclusions identify the board, firmware, and tested scope.
- Documentation, capability reports, and implementation parameters agree.
- Third-party SDKs, libraries, models, fonts, and media comply with their licenses.
- Every commit carries a DCO `Signed-off-by` that matches the author.
- Introduced third-party sources are recorded as described in [Licensing and provenance](docs/licensing.en.md).

Project-owned source and documentation use the [MIT License](LICENSE). Third-party content follows the [Third-party checklist](THIRD_PARTY.en.md) and its original licenses.

## OTA check response

### 3.0 dual-slot application firmware

OTA is off by default in the shared project. Initial support covers the dual-slot touchscreen
configurations of the LCKFB S3 and Waveshare P4 4.3C. Opt in with `tools/build_3_0.py --cloud-ota`,
select an empty `--out` directory outside the repository, and supply the approved HTTPS query
origin (scheme, host and optional port only) through `XIAOTAI_OTA_DEVICE_ORIGIN`.
Do not commit the address or staging directory. Only non-release validation builds accept
`--ota-validation VERSION BUILD`. Release builds use only the root `VERSION` file.
Both images require a three-part `3.0.x` version and a positive integer build number.

A successful check returns HTTP 200 and application code `200` (also accepts `0`).
The rules depend on `data.has_update`:

- `false`: this may be the only field in `data`. Non-conflicting extensions are also allowed.
  Any of `board_model`, `chip_model` and `firmware_family` returned must be strings matching
  the request. A wrong type or value, a nonempty download URL or a nonzero image size is a mismatch.
- `true`: all three fields must be present and match. Never fill missing fields from local data.
  The response must also contain a newer `firmware_version` and `build_number` pair (compare
  versions first, then builds on a tie), an HTTPS `url`, a positive `size` in bytes that fits
  the actual inactive slot, and a complete `sha256` digest.

The user checks manually in Settings → About / Update and explicitly confirms the displayed
candidate on the device. Installation waits for active sessions to drain. Both requests verify
HTTPS certificates and reject redirects. Downloads omit device authentication headers.
Cancellation is available during download, not during verification or commit. The device selects
the next boot slot only after verifying the received length, full-image SHA-256 and flash readback.
Neither waiting for restart nor a trial boot means success. Cross-series OTA from 2.x is not enabled.

### 2.x firmware

The server returns HTTP 200 and application code `200`. When `data.has_update`
is `false`, it is the only field in `data`. This example shows an available update.

```json
{
  "code": 200,
  "msg": "ok",
  "data": {
    "has_update": true,
    "release_id": "0de87b52-b793-42d0-a03b-807b340a9b07",
    "firmware_version": "2.0.0",
    "build_number": 120,
    "url": "https://example.com/device-ota.bin",
    "size": 1048576,
    "sha256": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
    "signature": "",
    "force": false,
    "changelog": "Fix device reconnection"
  }
}
```

The firmware uses the target version, build number, download URL, size, and SHA-256.
It compares the version triple first, then compares build numbers for equal versions.
OTA status reporting and signature verification are pending. Installation waits for an idle device.

The platform sends `{"type":"ota_check"}` to `device/sn_{device_id}/cmd`.
The MQTT transport acknowledges receipt. The firmware checks for updates when the
device is bound, online, and idle. The six-hour interval applies to connection and
reconnection checks. See the [serial commands](docs/development/SERIAL_COMMANDS.en.md#esp-and-bk7258-ota).
