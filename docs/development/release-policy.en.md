# Unified distribution versions and BIN release rules

[中文](release-policy.md) · [English](release-policy.en.md)

Starting with this migration, one distribution version has one GitHub Release and one complete BIN per flashable board/variant. Do not upload firmware ZIPs. Put the version first in filenames, and publish checksums and flashing instructions in the release body.

GitHub-generated Source code archives are not firmware and are outside this asset rule.

The Release title must exactly match its tag, for example `v1.2.0-beta.1`. Put board counts, models, and bilingual descriptions in the body.

## Timeline and versions

These unified milestones follow source history without rewriting board version history. The table records the unified version tags from that period.

Use the per-board index for current downloads. Older per-board Releases have been removed from GitHub, and their asset URLs no longer work.

Create annotated tags that state when and why a historical milestone was recorded; never backdate their creation to imply an original release date.

| Tag | Source date | Commit | Meaning |
|---|---|---|---|
| `v1.0.0` | 2026-11-06 | `01841cb8d0dee54e1d302e3b8ee92e66905a7903` | Five-board features and sound-recognition integration; retrospective source milestone |
| `v1.1.0` | 2026-11-11 | `0540ad0fe9c6166625220147ba8d0d822c5c1b77` | Unified five-board media buffering and four-viewer talkback; retrospective source milestone |
| `v1.2.0-beta.1` | 2026-11-21 | `1e9f0811f251c8d9fdab7b910ba2c74bc7596ec1` | PLC/FEC, SDK, serial recovery and lifecycle fixes |
| `v1.2.0-beta.2` | 2026-11-23 | `4dc2f93d278d0fcb39be9bc7f7bbfe651f000a55` | Five boards rebuilt with TiRTC 2.6.3, hardware acceptance pending |
| `v1.2.0-beta.3` | 2026-11-23 | `6b6a9d607f1f2bb181298ac32f068e011261bff6` | AI short-packet and concurrent admission fixes, shared maintenance console, hardware acceptance pending |
| `v1.2.0` | 2026-11-23 | `3db47969be8bd17bce5068a10fc4bbd65d51505f` | Stable distribution: AI talkback pause restoration and playback buffering changes, same source for five boards |

`v1.0.0` and `v1.1.0` are retrospective source tags with archives of actual historical complete BINs. Each board retains its original embedded version, build source, and hash; not all images were compiled from the unified tag.

M5 archives contain only ILI9342C; v1.1.0 reuses its older build.48. LCKFB S3 build.68 still has a known issue, so v1.1.0 should stay a pre-release. Older per-board Releases have been removed. The download page replaces those entries with the unified archives.

Reproduce historical source using the commit SHA in those notes.

Keep version tags immutable. A one-time cleanup of old per-board Releases does not authorize routine tag deletion.

Use `1.2.1` for compatible fixes, `1.3.0` for compatible features, and `2.0.0` for breaking changes; build counts do not determine minor versions.

## Distribution and firmware identities

For the historical beta.1 release, `1.2.0-beta.1` was the unified distribution version, not a newly compiled embedded firmware version. Reused builds retain their actual identities; do not claim that devices report `1.2.0`.

| Board / variant | Reused embedded firmware identity |
|---|---|
| LCKFB BK7258 | `1.0.2+build.99` |
| MGKFB BK7258 | `1.0.3+build.49` |
| LCKFB ESP32-S3 | `1.1.0+build.82` |
| Waveshare ESP32-P4 | `1.1.0+build.48` |
| M5 ILI9342C | `1.1.0+build.91` |

Record distribution version, channel, board ID, variant, embedded version, build number, original build commit, integrated commit, and download BIN SHA-256 in release notes. When build and release commits differ, retain source-equivalence evidence and distinguish the identities.

Starting with beta.2, all five boards use firmware base version `1.2.0`. Board build counters remain independent and monotonic, including failures and retries.

## Downloads

Use `v<distribution-version>_<board-id>[_<variant>]_<image-type>.bin`, optionally omitting the suffix for a sole default variant. The release overview and download page must map each BIN link to the board’s Chinese and English names and the matching homepage photograph, without a separate display column.

The image type must be included: `merged` for ESP or `all-app` for BK.

The current five boards have five complete images. Retain both version and hardware identity to prevent confusion after download.

```text
v1.2.0-beta.1_lckfb-bk7258_all-app.bin
v1.2.0-beta.1_mgkfb-bk7258_all-app.bin
v1.2.0-beta.1_lckfb-esp32s3_merged.bin
v1.2.0-beta.1_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin
v1.2.0-beta.1_m5stack-cores3-lite_ili9342c_merged.bin
```

## Local firmware artifacts

Native tools generate images and intermediate files in each board project's
`build/` directory. Store temporary build logs under the repository's `.local/`.

Deliver hardware-test artifacts under `output/validation/<release-version>-candidate/`,
with one directory per `<board-id>`. The packager defaults to the firmware
product version, for example `output/validation/2.0.0-candidate/`.

For a different release version, pass its candidate board directory to `--output`.
Record the source commit and build number in the delivery manifest.

For default destinations, the packager verifies the new packages before archiving
the previous candidate under `.local/firmware-history/`. It carries forward
packages for boards that were not repackaged. The previous multi-board manifest,
complete-image copies, and bundle travel with the archive.

With explicit `--output`, the caller manages older files. Generate new aggregate
delivery files from the current board packages and remove temporary build worktrees
after package validation.

Keep the internal validation ZIP, OTA BIN, and original complete BIN in the
board directory. Copy verified complete images to the candidate's `public/`
directory under the public filenames and record the hashes in
`public/SHA256SUMS.txt`.

ESP downloads are complete raw BINs merged using actual native `flasher_args.json` addresses, with base `0x0`. Verify every segment, address, total length, and `0xFF` padding. Include P4 OTA initialization data.

Full flashing overwrites NVS in gaps and requires Wi-Fi and binding setup again; configuration retention and OTA are not promised.

BK downloads are byte-identical copies of official `all-app.bin`, with only external filenames changed and SHA-256 checked. Use the board guide's BK serial tool and parameters, not esptool. A shared extension does not imply a shared format.

Prepare to reconfigure after full flashing; actual configuration effects depend on native partitions and flashing operations.

Maintainers retain split images, ELF files, manifests, checksums, and evidence without uploading them as default firmware assets. Continue internal validation with `tools/release_firmware.py --package <ZIP> --notes-file <notes>`; add `--merged <original-name-complete-BIN>` for ESP.

Then copy to public names and compare bytes without increasing build counters. Current tool tag/title output uses the legacy format; generate public names under this policy instead.

## Release gates and workflow

Branch from current `main`, use PR review, CI and Squash merge, and verify the integrated commit before release. Do not use `develop` or a permanent release integration branch. Protect both `refs/tags/v*` and historical `refs/tags/*-v*` against updates and deletion.

For one-time migration deletion, temporarily exclude only the exact old refs, then restore and verify protection. Verify actual GitHub settings; documentation alone does not enable protection.

Use the [bilingual template](../../.github/release_notes_template.md) and verify board-specific changes against an explicit baseline. Each section may list boards separately. Chinese and English versions must agree on identities, hashes, known issues, and validation scope.

Host checks and native builds with pending hardware testing permit only pre-release, never Latest; retain `BUILD_VERIFIED_HIL_PENDING`. Never substitute stale firmware for a failed variant; explain omissions.

After publication, read back the tag target, Release title, publication status, and asset metadata from GitHub.
Compare the complete asset set, filenames, upload state (`uploaded`), byte counts, and GitHub-provided
`digest` values (`sha256:<value>`) with the local release manifest.

Compute the BIN's SHA-256 locally. Matching digests and byte counts verify the upload. Before switching the stable index, also download the public BINs and verify their digests and sizes.

If GitHub has yet to generate the digest, query the metadata again later. Record missing digests as pending verification and investigate any digest or size mismatch.

`v1.0.0` is a historical stable archive, and `v1.1.0` stays a pre-release because of a known issue. The tags `v1.2.0-beta.1`, `v1.2.0-beta.2`, and `v1.2.0-beta.3` currently offer source only.

See [firmware downloads](../downloads.en.md) for per-board stable firmware and release history. Do not overwrite historical releases or assets.

Hardware acceptance applies to exact BIN bytes. An accepted BIN may be promoted to stable by external renaming without changing its hash. Changing embedded versions or recompiling requires new validation. Include only accepted boards/variants in stable releases; never borrow another variant's results.

Publish fixes as `beta.2` or later without overwriting `beta.1`.

## Stable publication and index sync

From an up-to-date `main` checkout containing the tool, use the publisher's authenticated `gh` account with release and PR access, Git credentials that can push ordinary branches to the same repository, and `curl` access to public assets.

Complete the existing build and hardware gates. Push the annotated tag for the verified main commit, then create a stable draft on GitHub and upload the verified public BINs.

Both overview sections must pair each canonical BIN link with the embedded build identity from the actual artifact, such as `2.1.5+build.308`.

Include one SHA-256 record per asset in each language. See the [release notes template](../../.github/release_notes_template.md) for the table format. The draft can use the expected public URL for each BIN.

After uploading, publish through the GitHub UI or `gh release`. For tags containing the workflow,
`release.published` starts Prepare firmware download index. It verifies the stable release, tag,
bilingual build identities, and the size, SHA-256, and embedded identity of the public BINs.

The workflow reads current `main` and pushes both pages to `docs/download-index-vX.Y.Z`.
The publisher opens the PR from the run summary. The PR goes through `Host tests`, review, and Squash merge.

Repository settings restrict PR creation by the Actions token. The job requests branch write
and PR read access. A publisher can also publish a draft and open the PR in the same command:

```bash
python3 tools/release_firmware.py --publish-draft vX.Y.Z
```

The command checks the tag, stable status, bilingual build identities, and assets, publishes the draft,
then reads back the release and reuses the same BIN verification and index generation.

Versions are compared numerically per board and variant. An older release can add a history entry while
newer board links stay current. The index goes live when the PR merges.

If main advances or a PR is already open, use `--sync-download-index vX.Y.Z` to refresh it as the publisher.
If assets are still propagating when the event runs, retry the run or use the same command when they
are available. `--check-download-index vX.Y.Z` validates published metadata, public BINs, and local indexes.

Tags predating the workflow can be synced with the publisher command. Opening PRs automatically from
a UI publication would additionally require a PR-writing identity accessible to automation, such as a
GitHub App installation with the required access. The current flow uses the publisher and retains main's protection.

GitHub's `release.published` also fires for pre-releases published from drafts. GitHub does not trigger this workflow for publications made with the Actions `GITHUB_TOKEN`. The command checks the release flags and `published_at` and compares versions per board instead of reading repository-wide `releases/latest`.

[GitHub release events](https://docs.github.com/en/actions/reference/workflows-and-actions/events-that-trigger-workflows#release) · [GitHub Actions token trigger rules](https://docs.github.com/en/actions/concepts/security/github_token#when-github_token-triggers-workflow-runs)

## Platform OTA files

ESP uses the application BIN. BK7258 uses the SDK RBL containing the compressed CP and AP images. Upload `<board-id>-<version>+build.<N>-ota.bin` to the OTA platform. Use the size and SHA-256 in the validation manifest. GitHub Release assets follow the public names above.
