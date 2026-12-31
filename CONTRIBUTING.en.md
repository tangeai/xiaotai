# Contributing to XiaoTai

[Quick start](README.en.md) · [Architecture and development](ARCHITECTURE.en.md) · [Contributing](CONTRIBUTING.en.md) · [All documentation](docs/README.en.md)

[中文](CONTRIBUTING.md) · [English](CONTRIBUTING.en.md)

Start fixes for XiaoTai 3.0 on `3.0`. Start features, chips and drivers on `3.1`. Describe the scenario, reproduction steps or expected outcome in an issue before choosing a branch and test plan.

## Prepare the environment

### Branch, PR, and release workflow

`main` is the default branch. Maintainers synchronize this stable release line from `3.0`. Check the [per-board stable index](docs/downloads.en.md) for installable firmware. Verify the default branch, source `VERSION` and available downloads separately.

| Task | Start and pull request (PR) target | Requirement |
|---|---|---|
| 3.0 fixes, necessary tests and documentation corrections | `3.0` → `3.0` | Sole version label `3.0` |
| Features, new boards, chips and drivers | `3.1` → `3.1` | Sole version label `3.1` |
| Urgent 2.1 fixes | `2.1` → `2.1` | Verify the upstream branch exists. If absent, ask a maintainer to confirm the base. Port fixes separately as needed. |
| Maintainer release sync | `3.0` → `main` | Release PRs only, with `release` |

**Check version labels before submission and merge.** Each 3.x issue and PR must carry exactly one matching version label. Correct missing, conflicting or mismatched labels first. Labels such as `documentation` and `interface-change` can coexist. Ask a maintainer if you lack labeling rights.

The [main branch check](.github/workflows/reject-main-pr.yml) tests for `release`. Authors and reviewers still check scope, version labels and target. Keep routine work off `main`, avoid `develop` and never push directly to a long-lived branch.

For a 3.0 documentation fix, first inspect your workspace, existing issues and open PRs. Preserve local work. Create one short-lived branch per issue from the latest target using `fix/`, `feat/`, `docs/` or `chore/`.

```bash
git status --short --branch
git fetch origin 3.0
git switch -c docs/board-guide origin/3.0
```

For features, use `git fetch origin 3.1` and `git switch -c feat/new-device origin/3.1`. External contributors fork first, configure `upstream`, branch from `upstream/<target>`, push to their fork and open a PR against the matching upstream line.

### GitHub settings and acceptance

Maintainers verify required PRs, checks, resolved discussions, linear history and protection from forced pushes and deletion. Match check names to the target workflows. Default Actions to read-only and grant write access per task.

Use a small PR to confirm that failures block merging, success permits integration and short branches are cleaned up as intended.

### Toolchains and builds

Use the [board catalog](docs/boards/README.en.md) to check the model, printed circuit board (PCB) revision, variant, software development kit (SDK) and compiler. ESP-IDF, Beken and Linux keep separate native projects. Preview the LCKFB S3 build for 3.0 from the repository root.

```bash
python3 tools/build.py --list-boards
python3 tools/build.py --board lckfb-szpi-esp32s3 --dry-run
```

Verify board ID, product and command. If TiRTC is missing, fetch and verify the official package using the [component manifest](net/rtc/sources.json). Call tests need a call-enabled build. Activate ESP-IDF per the board guide, check `idf.py --version` and remove `--dry-run` to compile.

### Rule index

| Scope | Authority | Checks |
|---|---|---|
| Collaboration, layers and protected paths | [AGENTS.md](AGENTS.md), [collaboration](docs/collaboration.md) (both Chinese), [architecture](ARCHITECTURE.en.md#directory-guide), [owners](.github/CODEOWNERS) | `tools/check_pr_ready.py`, `tools/check_3_0_boundaries.py` |
| Board identity, SDK, partitions and tools | `boards/<vendor>/<board>/board.json`, board guides, manifests and native scripts | `tools/build.py --validate`, builds and hardware tests |
| Products, interaction and media | [Requirements](docs/product/PRODUCT_REQUIREMENTS.md), [interaction](docs/product/PRODUCT_INTERACTION_PROFILES.md), [media contract](docs/product/MEDIA_CONTRACT.md) (Chinese) | Public interfaces and cross-board replays |
| Testing and coverage | [Test guide](tests/README.en.md) | `bash tools/check.sh`, hardware-in-the-loop (HIL) tests |
| Documentation and translation | [Documentation requirements](#documentation-requirements) | `test_repository_layout.py` and manual comparison |
| Versions, packages and delivery | [Release policy](docs/development/release-policy.en.md) | Packaging regressions, artifact checks and remote verification |
| Licensing and provenance | [Licensing](docs/licensing.en.md), [third-party inventory](THIRD_PARTY.en.md) | `dco`, `third-party` |

### Unified check workflow

A general check covers every category above. For a scoped request, include affected dependencies. Read applicable `AGENTS.md` files and run the full checks. Manually review bilingual navigation, hardware evidence, release scope and licensing.

For each category, report pass, issues found, pending or inapplicable with commands, files or records. Checking alone gives no permission to flash, push, publish or delete. Explain findings, impact and recommendations, including any omitted builds, hardware steps and remote checks.

## Choose the development path

Keep one problem per PR. Locate the change in the [seven layers](ARCHITECTURE.en.md) and check whether it changes a public contract.

```mermaid
flowchart TB
    Q{"Cross-layer contract or protected path?"} -->|Yes| C["Separate PR and owner approval"]
    C -->|Implement after contract merges| T{"Where does the change belong?"}
    Q -->|No| T
    T -->|Product policy or input| U["products / app"]
    T -->|Business logic or media| B["core/live / core/media"]
    T -->|Cloud protocol and transport| N["net"]
    T -->|Boards and devices| H["boards / hal"]
    T -->|Chips and startup| P["port / firmware"]
    U & B & N & H & P --> V["Update affected tests and docs"]
```

Submit cross-layer headers, schemas, dependency rules and protected changes separately with `interface-change` and [owner](.github/CODEOWNERS) approval. Specify requester, provider, inputs, outputs, errors, thread, frequency and acceptance criteria.

Attach an [architecture decision record (Chinese)](docs/adr/README.md) if needed. Submit implementation after the contract merges.

### Adding a board

1. Collect the official model, PCB revision, photos of both sides, schematic, devices, pins, power sequence, memory, partitions and flashing tools. Mark gaps `unknown` and verify them with probes or measurements.
2. Register a permanent ID in `boards/<vendor>/<board>/board.json`. Use the lowercase hyphenated official model. Add a revision suffix only for confirmed incompatible wiring. Treat renaming IDs or native projects as migration.
3. Record sources and evidence grades in a Hardware IR or probe report. Keep the board manifest hardware-only. Reuse logical devices and drivers. Select the product separately at build time.
4. Update the guide and catalog. Validate manifests, host tests, target builds and hardware. Record revision, commit, SDK, TiRTC version and firmware SHA-256.

### Adding a chip platform

Read the [porting guide (Chinese)](docs/framework/porting-new-chip.md). Pin the SDK, toolchain, linker script, boot path, partitions and application binary interface (ABI). Implement optional capabilities in `port/` with a minimal native project in `firmware/`.

Verify boot, console, memory and networking before integrating the first board, capability reporting, media and sessions. Add the target to the build matrix and test contracts, crash symbolization, weak-network recovery and hardware behavior. Revisit driver abstractions with the second board.

## Manual and AI-assisted development

People and AI tools use the same evidence. Read root and local `AGENTS.md` files, then the [relevant guide (Chinese)](docs/skills/Skill清单与推荐指南总览.md). Specify board ID, versions, sources, minimal reproduction, sanitized logs, permitted console and flashing actions, and data or partitions to preserve.

Test assumptions with a small probe. Follow events and data to the first mismatch. Record media direction, stream ID, codec, rate, frame count, return code and session generation. Keep rules and thresholds intact. AI-generated changes require independent review.

## Product and media changes

- [Product manifests](products/) select policy. Each field needs a consumer and observable effect. Missing or zero values must leave sensitive capabilities off. The UI maps inputs and reads snapshots. `core/` owns business state.
- Before changing buttons, voice or flows, read the [interaction guide](docs/product/PRODUCT_INTERACTION_PROFILES.md) and [legacy adapter notes](product/interaction/README.md) in Chinese.
- Only MQTT messages and explicit entry trigger [room assignment refresh (Chinese)](docs/product/PRODUCT_INTERACTION_PROFILES.md#64-房间分配刷新). By default, double-pressing the idle main key starts a voice call in XiaoTai.
- For codec, stream, resolution, frame rate, bitrate or acoustic echo cancellation (AEC) changes, update the [media contract (Chinese)](docs/product/MEDIA_CONTRACT.md), capability reports and tests. Check [pitfalls](docs/development/pitfalls.en.md) first.

### Shared implementations and cross-board regression

Follow the [cross-board policy (Chinese)](docs/product/MEDIA_CONTRACT.md#跨板策略一致性). Share service policy and limit board overrides to resource budgets. Add each adapter to the same replays in `tools/tests/test_media_queue_policy.py`.

Implement new jitter buffers or packet loss concealment separately. Switch only after host regression and hardware comparison. List all affected targets. Build and test both LCKFB and MGKFB for shared BK7258 driver or SDK patch changes.

For ringtone handoffs, also test AI, H5, device calls and room push-to-talk. Keep migrations and fixes separate.

### Firmware log levels

Use `INFO` for startup and state changes, `ERROR` for blocking steps and codes, `WARN` for recoverable faults and fallback, and `DEBUG` for timing and queue metrics. Report the first repeated fault, then rate-limit and count.

### Tool directories

The [tool index (Chinese)](tools/README.md) lists build and package entry points. Put shared logic in `tools/firmware/`, reusable diagnostics in `tools/diagnostics/` and regressions in `tools/tests/`. Keep one-off scripts, logs and captures in `.local/diagnostics/`.

### Firmware versions and releases

Follow the [release policy](docs/development/release-policy.en.md). Documentation changes alone do not bump firmware. Record the release tag, build-time `VERSION`, runtime version and build number from evidence. Filenames alone cannot establish identity.

#### Building and packaging

Use `tools/build.py` for cross-platform builds. Select one board and variant per build. `--release` selects configuration.

Reuse the same product, variant, output and profile for packaging without advancing the build number. Follow the [local artifact rules](docs/development/release-policy.en.md#local-firmware-artifacts).

The traditional full-image packager currently supports only `lckfb-esp32s3`, `lckfb-bk7258` and `mgkfb-bk7258`. Specify `--board`. Package either BK release build with `--beken-build-profile release`.

Full images and application validation bundles have different purposes. Omitting `--board` fails preflight. Retain native files, configuration and identity for the selected build. Rebuild if files are missing.

The shared ESP [validation ZIP (Chinese)](firmware/esp-idf/common/chips/README.md#单板构建与验证包) requires the same clean commit, a `3.x.y` version, a positive build number and a valid receipt. Point `--build-dir` to that build’s `build/` folder.

This bundle contains the app and symbols. Never write it at `0x0`. S31 uses an app and IrisFW. Check [ten-board assets](docs/development/release-policy.en.md#downloads). The RV1106 USB ZIP is for first installs only.

#### Release notes template

Use the [bilingual template](.github/release_notes_template.md), Chinese first. Include Overview, Added, Changed, Fixed, Known issues and outstanding work, Validation, then Downloads and upgrade. Use “无 / None” for empty categories.

Compare each board against an explicit baseline for the same variant. Verify triggers, behavior changes, upgrade impact, known risks and acceptance scope. Include actual photos, links, embedded identities, sizes and hashes.

Remove placeholders and compare translations. Tools check structure. Publishers verify content. Mark test releases as pre-releases, leave Latest unchanged and preserve the stable index.

#### OTA check response

These rules govern over-the-air (OTA) updates.

##### 3.0 dual-slot application firmware

OTA is off by default in the shared project. Initial support covers the dual-slot touchscreen
configurations of the LCKFB S3 and Waveshare P4 4.3C.

Opt in with `tools/build_3_0.py --cloud-ota`,
select an empty `--out` directory outside the repository, and supply the approved HTTPS query
origin (scheme, host and optional port only) through `XIAOTAI_OTA_DEVICE_ORIGIN`.

Do not commit the address or staging directory. Only non-release validation builds accept
`--ota-validation VERSION BUILD`. Release builds use only the root `VERSION` file.
Both images require a three-part `3.0.x` version and a positive integer build number.

A successful check returns HTTP 200 and application code `200` (also accepts `0`).
Check `data.has_update` before reading the remaining fields.

- When `false`, this may be the only field in `data`. Non-conflicting extensions are also allowed.
  Any of `board_model`, `chip_model` and `firmware_family` returned must be strings matching
  the request. A wrong type or value, a nonempty download URL or a nonzero image size is a mismatch.
- When `true`, all three fields must be present and match. Never fill missing fields from local data.
  The response must also contain a newer `firmware_version` and `build_number` pair (compare
  versions first, then builds on a tie), an HTTPS `url`, a positive `size` in bytes that fits
  the actual inactive slot, and a complete `sha256` digest.

The user checks manually in Settings → About / Update and explicitly confirms the displayed
candidate on the device. Installation waits for active sessions to drain. Both requests verify
HTTPS certificates and reject redirects. Downloads omit device authentication headers.

Users can cancel only during download. The device selects
the next boot slot only after verifying the received length, full-image SHA-256 and flash readback.
Neither waiting for restart nor a trial boot means success. Cross-series OTA from 2.x is not enabled.

##### 2.x firmware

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
reconnection checks. Check command availability in that firmware’s console help.

## Testing requirements

Use test-driven development for behavior changes and bug fixes. Reproduce failure through the affected public interface, implement the change, pass the same test and register it in `tools/check.sh`. Explain existing coverage for documentation and behavior-preserving refactors.

For board, layout or build dispatch changes, also run these checks.

```bash
python3 tools/build.py --validate
python3 -m unittest discover -s tools/tests -v
```

| Status | Evidence |
|---|---|
| Host or CI verified | Commands and exit codes or continuous integration (CI) records |
| Built | Target, variant, version, complete build log and artifact |
| Hardware verified | Exact hardware, firmware hash, steps and results |
| Hardware verification pending | Completed host checks or builds and outstanding hardware steps |

## Documentation requirements

Explain who operates which device, inputs, success signals and recovery. Keep one topic per paragraph and ordinary paragraphs within 320 characters in both languages. Expand abbreviations on first use. The home page covers purpose, selection, downloads and first use. Board guides hold details.

Order each guide by flashing, first use, specifications, media parameters, dependencies, schematics, development, build, tests, troubleshooting, validation status and limits. Link official sources. Local copies in `.tools/` and `.references/` must never become hidden dependencies.

### Public documentation and translation scope

Maintain English versions of the root `README.md` and these Chinese sources. The list defines scope. Also update existing pairs outside it together.

| Category | Chinese source |
|---|---|
| Architecture | `ARCHITECTURE.md` |
| Contributing | `CONTRIBUTING.md` |
| Third-party information | `THIRD_PARTY.md` |
| Licensing and provenance | `docs/licensing.md` |
| Documentation index | `docs/README.md` |
| Firmware downloads | `docs/downloads.md` |
| Version migration | `docs/migration/2.x-to-3.0.md` |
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

### Translation and synchronization checks

Verify Chinese first. Update the adjacent `<name>.en.md` and link both ways. Compare sections, anchors, commands, protocols, models, versions, addresses, parameters, hashes, limits and evidence grades. Prefer English targets or keep the original link with a language label.

Translate lasting guidance in `pitfalls.md` and procedures in the test guide. Leave historical test results in their original language.

### Internal materials and retention

Use `docs/product/` for developer contracts. Keep it out of public usage navigation. Exclude internal experiments, regression logs and third-party originals from bulk translation. Keep temporary reports in `.local/` or `tests/.local/`.

Preserve historical validation, hardware sources, hashes, design rationale and licensing with version scope. Check references and dependencies before moving material.

## Before committing

Before opening a PR or submitting revisions, synchronize and check first. This example uses 3.0. Substitute the actual target for other lines. Rebase on the latest target and rerun before merge.

```bash
git fetch origin 3.0
python3 tools/check_pr_ready.py --base origin/3.0
bash tools/check.sh
python3 tools/check_3_0_boundaries.py
python3 tools/build.py --validate
```

As applicable, run `python3 tools/check_port_contract.py`, `python3 tools/generate_3_0_config.py --all --check` and `python3 tools/run_3_0_host_tests.py`. Address failures, warnings and skips. Review the diff, artifacts, private data and third-party sources.

### Licensing and sign-off

Original code and documentation use [MIT](LICENSE). Register licenses and sources for libraries, fonts, models and media. Sign every commit under the Developer Certificate of Origin (DCO) with `git commit -s`. Check that `Signed-off-by` matches the author.

Use `Refs #<issue>` in the body to keep multi-PR issues open. Fill the [PR template (Chinese)](.github/pull_request_template.md) with target, layer, interface impact, evidence and gaps. Push the short branch. Resolve discussions and verify required checks on the latest commit.

The team reviews ordinary changes. Owners approve protected paths. The project lead squash-merges. Verify the actual merged commit, rerun full checks and repeat relevant builds and hardware tests. Before cleanup verify the merged branch tip or reachability and preserve extra commits and local edits.
