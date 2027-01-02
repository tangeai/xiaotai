#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Validate workflow inputs and the boundary between build and publication."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile

from firmware_version import read_repo_version

COUNTS = {"esp_idf": 7, "beken": 2, "rv1106": 1}
IMAGE = re.compile(r"ghcr\.io/tangeai/[a-z0-9]+(?:[._/-][a-z0-9]+)*@sha256:[0-9a-f]{64}")


def check_image(name, value):
    if not IMAGE.fullmatch(value):
        raise ValueError(f"Set repository variable {name} to ghcr.io/tangeai/<image>@sha256:<64 lowercase hex> "
                         "(see tools/firmware/containers/README.md)")


def plan(path):
    report = json.loads(path.read_text(encoding="utf-8"))
    version = os.environ["VERSION"]
    tag = os.environ["TAG"]
    if report["status"] != "PASS" or report["version"] != version or tag != "v" + version:
        raise ValueError("tag/version mismatch")
    # The firmware VERSION parser is stricter than the offline inventory parser.
    with tempfile.TemporaryDirectory() as tmp:
        (Path(tmp) / "VERSION").write_text(version + "\n", encoding="utf-8")
        read_repo_version(Path(tmp))
    matrix = report["matrix"]
    if {k: len(v["include"]) for k, v in matrix.items()} != COUNTS:
        raise ValueError("platform coverage changed, review the full release inventory")
    boards = {}
    for platform, group in matrix.items():
        for row in group["include"]:
            key = row["board_id"]
            if key in boards or row["platform"] != platform or not re.fullmatch("[a-z0-9-]+", key):
                raise ValueError("duplicate or inconsistent board")
            boards[key] = row["assets"]
    assets = report["expected_assets"]
    names = [name for files in boards.values() for name in files]
    if len(set(assets)) != 12 or sorted(names + [tag + "_SHA256SUMS.txt"]) != assets:
        raise ValueError("incomplete public inventory")
    for name in ("XIAOTAI_BK7258_BUILDER_IMAGE", "XIAOTAI_RV1106_BUILDER_IMAGE"):
        try:
            check_image(name, os.getenv(name, ""))
        except ValueError as error:
            # Each private job enforces this again before login, leaving ESP independent.
            print(f"::warning::{error}")
    with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
        for name in ("version", "tag", "dry_run", "prerelease"):
            print(f"{name}={os.environ[name.upper()]}", file=output)
        for key, value in dict(matrix, boards=boards, expected_assets=assets).items():
            print(f"{key}={json.dumps(value, separators=(',', ':'))}", file=output)


def collect():
    boards = json.loads(os.environ["BOARDS"])
    # Keep per-board directories until checked. Merging first can hide duplicates.
    public = Path("public")
    public.mkdir()
    symbols = Path("encrypted")
    symbols.mkdir()
    for board, names in boards.items():
        for kind, expected, destination in (("public", names, public),
                                             ("symbols", [board + ".tar.gz.age"], symbols)):
            folder = Path("incoming") / f"release-{kind}-{board}"
            if sorted(p.name for p in folder.iterdir()) != sorted(expected):
                raise ValueError(f"{board}: wrong {kind} inventory")
            for name in expected:
                source = folder / name
                if source.is_symlink() or not source.is_file() or not source.stat().st_size:
                    raise ValueError(f"invalid {name}")
                if kind == "symbols":
                    with source.open("rb") as stream:
                        if stream.readline(32) != b"age-encryption.org/v1\n":
                            raise ValueError(f"unencrypted symbols for {board}")
                shutil.move(source, destination / name)


def notes():
    tag = os.environ["TAG"]
    base = f"https://github.com/{os.environ['GITHUB_REPOSITORY']}/releases/download/{tag}"
    sha = os.environ["GITHUB_SHA"]
    table = ["| Artifact | Bytes | SHA-256 |", "| --- | ---: | --- |"]
    for asset in sorted(Path("public").iterdir()):
        digest = hashlib.sha256(asset.read_bytes()).hexdigest()
        table.append(f"| [{asset.name}]({base}/{asset.name}) | {asset.stat().st_size} | <code>{digest}</code> |")
    print(f"""## 中文

### 版本概览
{tag} · 源码 {sha} · 仅供草稿核对。发布前请逐板补齐比较基线、变更与实测记录。

### 新增
待维护者核对。

### 调整
待维护者核对。

### 修复
待维护者核对。

### 已知问题与遗留事项
未完成实板验收，禁止直接转正。

### 验证情况
已编译，待实板验证（BUILD_VERIFIED_HIL_PENDING）。

### 下载与升级
先备份。Mosaico 仅写应用至 0x210000 或使用兼容的 IrisFW，禁止整片擦写。
其他 ESP 整片覆盖 NVS。BK 使用本板 BKFIL，保留校准区。幸狐 USB ZIP 仅供首装。附件见下表。

## English

### Overview
{tag} · Source {sha} · Draft only. Complete per-board baselines, changes and hardware records before publishing.

### Added
Pending maintainer review.

### Changed
Pending maintainer review.

### Fixed
Pending maintainer review.

### Known issues and outstanding work
Hardware acceptance is pending. Do not promote to a stable release.

### Validation
Built, pending hardware validation (BUILD_VERIFIED_HIL_PENDING).

### Downloads and upgrade
Back up first. Mosaico accepts the application at 0x210000 or compatible IrisFW only. Never erase the chip.
Other merged ESP images overwrite NVS. Use BKFIL for the matching board and preserve calibration.
The Luckfox USB ZIP is for first installation only.

""" + "\n".join(table))


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    try:
        command = sys.argv[1]
        if command == "image":
            check_image(os.environ["IMAGE_VAR"], os.environ.get("IMAGE", ""))
        elif command == "plan":
            plan(Path(sys.argv[2]))
        elif command == "collect":
            collect()
        elif command == "notes":
            notes()
        else:
            sys.exit("unknown release operation")
    except (ValueError, OSError, KeyError) as exc:
        sys.exit(str(exc))
