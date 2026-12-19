# Agent guidance

范围内的可逆操作自行决定。只有操作可能导致数据丢失、需求发生冲突，或必须由用户拍板时，才询问用户。

Before starting a development task, read the
[branch, PR, and release workflow](CONTRIBUTING.md#分支pr-与发布流程).
Start a short-lived branch from the latest upstream `main`, preserve existing
uncommitted work, and submit a focused PR to `main`. Do not create or use
`develop` as a development or integration branch. Verify the merged commit
before tagging or releasing; retain the board-specific build and HIL gates.
After a PR merges, verify that the local branch tip is the PR's merged head
or is already reachable from the target branch, then delete the local PR
branch before handoff. Preserve any additional commits and worktree changes.

When the user asks for “检查” or a general project check without a scope, follow
[the unified check workflow](CONTRIBUTING.md#统一检查约定) and cover every category
in the rule index. For a scoped request, check that scope and affected dependencies.
Report passed, failed, pending, and not-applicable checks with evidence.

When changing behavior or fixing a defect, read
[`tests/README.md`](tests/README.md) and use a red-green
loop through the affected public interface. Add or strengthen a regression test
that fails before the implementation change, register it in `tools/check.sh`,
and run `bash tools/check.sh` before completion. For documentation-only changes
or mechanical refactors that preserve behavior, state which existing tests
cover the change instead of adding a tautological test. Report the test evidence
and any remaining hardware verification in the final handoff.

When adding a board or changing media behavior or buffering parameters, read
[the cross-board media policy](docs/product/MEDIA_CONTRACT.md#跨板策略一致性).
Select policy by business, reuse the common implementation on every board, and
limit board overrides to resource budgets. Add each adapter to the same behavior
replays in `tools/tests/test_media_queue_policy.py`; policy changes require all
affected board builds. Keep unverified hardware outcomes explicit.

When adding a board, changing project layout, or editing build dispatch, read
[the architecture](ARCHITECTURE.md) first. Register hardware in
`boards/<vendor>/<board>/board.json`, then run:

```bash
python3 tools/build.py --validate
python3 -m unittest discover -s tools/tests -v
```

Keep ESP-IDF and Beken as separate SDK projects. Reuse product behavior through
stable C interfaces and platform adapters; keep GPIO, buses, DMA, clocks, power
sequencing, and peripherals in board/platform code. During migration, preserve
the existing project directories and use `tools/build.py` as the only new
cross-platform dispatch interface.

Treat a board manifest as build metadata, not hardware proof. Hardware claims
belong in the referenced Hardware IR or probe report and retain their evidence
grade. A build selects exactly one board and one variant.

Before building, packaging, creating or editing a GitHub Release, or replacing
online assets, read [firmware versions and releases](CONTRIBUTING.md#固件版本与发布).
For tag creation, release notes, assets, or download-link changes, also read
[the unified release policy](docs/development/release-policy.md) and use its
public naming rules and completion checks. Native build scripts and board
guides define artifact paths; the rule index in
[CONTRIBUTING.md](CONTRIBUTING.md#约束规则索引) identifies each other authority.

When delivering local firmware, export packages to the fixed
[local candidate directory](docs/development/release-policy.md#本地固件产物).
Link that directory in the handoff and keep temporary logs under `.local/`.

When adding tooling, follow the [tool directory rules](CONTRIBUTING.md#工具目录).
Keep investigation-specific scripts and captures under `.local/diagnostics/`.

When drafting or editing release notes, use the
[bilingual release template](.github/release_notes_template.md) and follow
[the release-note rules](CONTRIBUTING.md#发布说明模板).
Verify board-specific changes against an explicit baseline and publish matching
Chinese and English sections, including unresolved issues and validation scope.

When changing UI, buttons, voice controls, or user-visible flow, read
[`PRODUCT_INTERACTION_PROFILES.md`](docs/product/PRODUCT_INTERACTION_PROFILES.md)
and [`product/interaction/README.md`](product/interaction/README.md). Keep
business state in the product runtime; interaction adapters emit intents and
render its view model. Select explicit interaction and layout profiles in each
board variant. Physical quick-call keys and the home call button select the first WeChat contact
in platform order; when none exists, show contact authorization guidance.

When changing room-assignment triggers, read the room-assignment section in
[`PRODUCT_INTERACTION_PROFILES.md`](docs/product/PRODUCT_INTERACTION_PROFILES.md#64-房间分配刷新).
MQTT and an explicit user entry are the only assignment refresh intents: the
Room page for `touch-full`, or long PTT while disconnected for
`display-key`/`headless-key`.

## 3.0 branch layering

> **Architecture baseline update (2026-12-19)**: As of 2026-12-19,
> [the architecture PRD v2.1](docs/framework/architecture/prd-framework-architecture.md)
> is the sole authoritative architecture baseline for xiaotai. The legacy
> six-layer docs (`README.3.0.md`, `docs/architecture/`, `docs/framework/分层目录与Agent-Skill协作框架.md`,
> and `skills/`) are retained for historical reference until full rewrite and
> dependency-matrix gate migration during P0 code splitting.

On the `3.0` branch, read [README.3.0.md](README.3.0.md) and
[the layer framework](docs/framework/分层目录与Agent-Skill协作框架.md) before
changing code. Map every changed file to one of the six layers, change only one
layer per PR, and run [the master gate skill](skills/master-gate/SKILL.md)
before opening the PR; paste its verdict into the PR description. Layer rules
are recommended guidelines: a PR that breaks them is sent back, and a PR may
propose a rule change that takes effect once reviewed. Code still under
`product/` and `platforms/` keeps the rules above until it migrates into the
3.0 layer directories.
