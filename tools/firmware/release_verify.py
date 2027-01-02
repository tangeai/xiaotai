#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate a release matrix, write public SHA256SUMS or verify a complete release offline."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
import tarfile
import tempfile
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from firmware import board_registry as registry, product_build, release_payloads as payloads
from firmware.firmware_version import VERSION_PATTERN

SUFFIXES = {"merged": ("_merged.bin",), "app_irisfw": ("_app.bin", ".irisfw"),
            "all-app": ("_all-app.bin",), "usb": ("_usb.zip",)}
RETIRED = re.compile(r"(?:\b(?:blob|tree)|raw\.githubusercontent\.com/tangeai/xiaotai)/3\.0(?![\w.-])", re.I)
INVALID = (ValueError, KeyError, TypeError, AttributeError, IndexError, EOFError, RuntimeError,
           struct.error, zipfile.BadZipFile, tarfile.TarError, zlib.error)


def exclusion(board):
    # The full public set includes shared 3.x boards still marked bring-up
    # in the legacy download index. Account for every non-candidate explicitly.
    if board.data["schema_version"] == 1:
        return "2.x standalone project"
    if board.project_dir == registry.BYLE_APP and not board.released:
        return "diagnostic link only"
    if (board.id == "lckfb-szpi-esp32s31" and not board.released and
            product_build.supports_s31_single_slot(board.data)):
        return "single-slot bring-up without a public firmware release"
    return None


def platform_mode(board):
    target = board.data["target"]
    pair = board.data["platform"], board.project_dir
    if pair == ("esp-idf", registry.GENERIC_APP) and target in payloads.VALIDATION_CHIPS:
        launcher = "launcher_wifi" in board.data["wiring"]
        if target == "esp32s31" and not launcher and not board.manifest_path.with_name(
                "sdkconfig.single-slot.defaults").is_file():
            raise ValueError(f"{board.id}: missing S31 flash layout")
        return "esp_idf", "app_irisfw" if launcher else "merged"
    if pair == ("beken", registry.BEKEN_APP) and target == "bk7258":
        return "beken", "all-app"
    if pair == ("linux", registry.LINUX_APP) and target == "rv1106":
        return "rv1106", "usb"
    raise ValueError(f"{board.id}: unsupported release target {target} in {board.project_dir}")


def release_plan(boards, version):
    base, sep, suffix = version.partition("-")
    if not VERSION_PATTERN.fullmatch(base) or (sep and not re.fullmatch(r"(rc|alpha|beta)\.[1-9][0-9]*", suffix)):
        raise ValueError("expected X.Y.Z or X.Y.Z-{alpha,beta,rc}.N")
    matrix = {name: {"include": []} for name in ("esp_idf", "beken", "rv1106")}
    excluded = {}
    sums = f"v{version}_SHA256SUMS.txt"
    names = [sums]
    for board in sorted(boards, key=lambda b: b.id):
        reason = exclusion(board)
        if reason:
            excluded[board.id] = reason
            continue
        platform, mode = platform_mode(board)
        variants = board.data["variants"]
        updater = any(co.get("firmware", {}).get("provisioning") == "factory-updater"
                      for co in board.data.get("coprocessors", {}).values())
        for variant in sorted(item["name"] for item in variants):
            prefix = f"v{version}_{board.id}" + (f"_{variant}" if len(variants) > 1 else "")
            assets = [prefix + end for end in SUFFIXES[mode]]
            names.extend(assets)
            matrix[platform]["include"].append(dict(
                board_id=board.id, platform=platform, target=board.data["target"], variant=variant,
                artifact_mode=mode, needs_factory_updater=updater, assets=assets))
    if len(names) == 1 or len(set(names)) != len(names):
        raise ValueError("empty or ambiguous release inventory")
    return dict(matrix=matrix, excluded=excluded, expected_assets=sorted(names), checksums=sums)


def inventory(folder, plan, generate):
    names = set(plan["expected_assets"])
    existing = {p.name for p in folder.iterdir()}
    missing = names - existing
    if generate:
        missing.discard(plan["checksums"])
    invalid = [name for name in sorted(existing & names)
               if (folder / name).is_symlink() or not (folder / name).is_file()]
    if missing or existing - names or invalid:
        raise ValueError(f"missing {sorted(missing)}, unexpected {sorted(existing - names)}, invalid {invalid}")


def write_checksums(folder, plan):
    lines = []
    for name in plan["expected_assets"]:
        if name != plan["checksums"]:
            digest = hashlib.sha256((folder / name).read_bytes()).hexdigest()
            lines.append(f"{digest}  {name}\n")
    with tempfile.TemporaryDirectory(dir=folder) as tmp:
        temp = Path(tmp) / plan["checksums"]
        temp.write_bytes("".join(lines).encode())
        temp.replace(folder / plan["checksums"])


def metadata(args, boards):
    tag = "v" + args.version
    if args.tag is not None and args.tag != tag:
        raise ValueError(f"tag must be {tag}")
    if args.release_title is not None and args.release_title != tag:
        raise ValueError(f"release title must be {tag}")
    if args.notes_file is not None:
        notes = args.notes_file.read_text(encoding="utf-8")
        if RETIRED.search(notes):
            raise ValueError("release notes reference the retired branch")
        products = {registry.default_product(board) for board in boards if not exclusion(board)}
        for product in sorted(products):
            branding = json.loads((ROOT / product).read_text(encoding="utf-8")).get("branding")
            display_name = branding.get("display_name") if isinstance(branding, dict) else None
            if isinstance(display_name, str) and display_name.strip() and display_name + "伴侣" in notes:
                raise ValueError("release notes contain retired product name")
        if payloads.has_user_path(notes.encode()):
            raise ValueError("release notes contain a local user path")


def inspect(row, board, data, version):
    mode = row["artifact_mode"]
    if mode == "merged":
        return payloads.merged(board, data[0], version)
    if mode == "app_irisfw":
        return payloads.iris_pair(board, *data, version)
    if mode == "all-app":
        return payloads.beken(data[0], version)
    if mode == "usb":
        return payloads.usb(data[0], version)
    raise ValueError(f"unsupported artifact mode {mode}")


def verify(args, boards, report):
    metadata(args, boards)
    sums = report["checksums"]
    raw = (args.assets_dir / sums).read_bytes()
    payloads.scan(raw, args.version, sums)
    try:
        entries = payloads.read_sums(raw)
    except ValueError as exc:
        raise ValueError(f"{sums}: {exc}") from exc
    diff = set(entries) ^ (set(report["expected_assets"]) - {sums})
    if diff:
        raise ValueError(f"{sums}: inventory mismatch {sorted(diff)}")
    results = report["verified"] = {}
    by_id = {b.id: b for b in boards}
    for group in report["matrix"].values():
        for row in group["include"]:
            label = ", ".join(row["assets"])
            data = []
            before = len(report["errors"])
            for name in row["assets"]:
                body = (args.assets_dir / name).read_bytes()
                if hashlib.sha256(body).hexdigest() != entries[name]:
                    report["errors"].append(f"{sums}: SHA-256 mismatch for {name}")
                try:
                    payloads.scan(body, args.version, name)
                except ValueError as exc:
                    report["errors"].append(str(exc))
                data.append(body)
            try:
                detail = inspect(row, by_id[row["board_id"]], data, args.version)
                if len(report["errors"]) == before:
                    results[label] = detail
            except INVALID as exc:
                report["errors"].append(f"{label}: {exc}")


def markdown(report):
    lines = [f"## {report['command']} v{report['version']} — {report['status']}", ""]
    lines.extend(f"- FAIL: {message}" for message in report["errors"])
    if "matrix" in report:
        lines += [f"Expected files: {len(report['expected_assets'])} including {report['checksums']}", ""]
        for platform, group in report["matrix"].items():
            lines.append(f"### {platform}")
            for row in group["include"]:
                assets = ", ".join(row["assets"])
                detail = report.get("verified", {}).get(assets, row["artifact_mode"])
                lines.append(f"- {assets} — {detail}")
        lines += ["", "### Excluded manifests"]
        lines.extend(f"- {name} — {why}" for name, why in report["excluded"].items())
    return "\n".join(lines) + "\n"


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for name in ("matrix", "checksums", "verify"):
        sub = commands.add_parser(name)
        sub.add_argument("--version", required=True, help="e.g. 3.1.0-rc.1 (without v)")
        if name != "matrix":
            sub.add_argument("--assets-dir", required=True, type=Path)
        if name == "verify":
            sub.add_argument("--tag")
            sub.add_argument("--release-title")
            sub.add_argument("--notes-file", type=Path)
        output = sub.add_mutually_exclusive_group()
        output.add_argument("--json", action="store_true", help="machine-readable report (default)")
        output.add_argument("--markdown", action="store_true")
        sub.add_argument("--summary-out", type=Path, help="write Markdown outside the public directory")
    return parser.parse_args(argv)


def summary_path(args):
    summary = args.summary_out
    if not summary or args.command == "matrix":
        return summary
    if args.assets_dir.resolve() in summary.resolve().parents:
        raise ValueError("summary must be outside the public directory")
    if summary.exists():
        notes = getattr(args, "notes_file", None)
        if summary.stat().st_nlink != 1 or (notes and summary.samefile(notes)):
            raise ValueError("summary must not overwrite an input or shared file")
    return summary


def main(argv=None):
    args = parse_args(argv)
    report = dict(command=args.command, version=args.version, errors=[])
    summary = None
    try:
        summary = summary_path(args)
        boards = registry.load_boards(ROOT)
        report.update(release_plan(boards, args.version))
        if args.command != "matrix":
            inventory(args.assets_dir, report, args.command == "checksums")
            if args.command == "checksums":
                write_checksums(args.assets_dir, report)
            else:
                verify(args, boards, report)
    except INVALID as exc:
        report["errors"].append(str(exc))
    except OSError as exc:
        report["errors"].append(f"{Path(exc.filename or 'input').name}: {exc.strerror}")
    report["status"] = "FAIL" if report["errors"] else "PASS"
    if summary:
        try:
            summary.write_text(markdown(report), encoding="utf-8")
        except OSError as exc:
            report["status"] = "FAIL"
            report["errors"].append(f"summary: {exc.strerror}")
    print(markdown(report) if args.markdown else json.dumps(report, sort_keys=True, ensure_ascii=False) + "\n",
          end="")
    return int(bool(report["errors"]))


if __name__ == "__main__":
    sys.exit(main())
