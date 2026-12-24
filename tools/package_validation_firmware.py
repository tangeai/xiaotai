#!/usr/bin/env python3
"""Package registered firmware images for hardware validation."""

from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from datetime import datetime, timezone
from pathlib import Path

from firmware.board_registry import Board, find_board, load_boards
from firmware.esp_validation_package import (add_file, git_output, package_board, sha256,
                                    VERIFICATION_STATUSES, verification_readme_status)
from firmware.firmware_version import FirmwareVersion, lock_exclusive, read_board_version
from merge_esp_firmware import merge_package



def beken_build_root(project_dir: Path, target: str, profile: str,
                     variant: str | None = None) -> Path:
    """Use the SDK project directory; identity guards profile/variant selection."""
    if variant:
        if not re.fullmatch(r'[a-z][a-z0-9-]*', variant):
            raise ValueError('invalid Beken variant')
    if profile not in ('release', 'development'):
        raise ValueError(f"unsupported Beken build profile: {profile}")
    return project_dir / "build" / target / project_dir.name


def package_beken(root: Path, board: Board, output_dir: Path,
                  build_profile: str = "development",
                  verification_status: str = "BUILD_VERIFIED_HIL_PENDING",
                  variant: str | None = None) -> Path:
    project_dir = board.project_path(root)
    target = board.data["target"]
    if board.data.get('variants'):
        variant = variant or board.default_variant()
        if not board.has_variant(variant):
            raise ValueError(f'{board.id}: unknown variant {variant}')
    build_root = beken_build_root(project_dir, target, build_profile, variant)
    package_dir = build_root / "package"
    application = package_dir / "all-app.bin"
    ota_image = package_dir / "app_pack.rbl"
    ap_elf = build_root / f"{target}_ap" / "app.elf"
    identity_file = build_root / "build_identity.json"
    cp_elf = build_root / target / "app.elf"
    partition_dir = build_root / "partitions"
    version_file = project_dir / "VERSION.md"
    version_match = re.search(r"`([^`]+)`",
                              version_file.read_text(encoding="utf-8"))
    if version_match is None:
        raise ValueError(f"missing firmware version in {version_file}")
    version = str(FirmwareVersion.parse(version_match.group(1)))
    records: list[dict[str, object]] = []

    required = (
        application,
        ota_image,
        ap_elf,
        cp_elf,
        package_dir / "build_summary.txt",
        partition_dir / "bk_package.json",
        partition_dir / "partitions.json",
        identity_file,
    )
    missing = [str(path) for path in required if not path.is_file()]
    if missing:
        raise FileNotFoundError("missing Beken build artifacts: " + ", ".join(missing))

    identity = json.loads(identity_file.read_text(encoding="utf-8"))
    if identity.get('build_profile') != build_profile:
        raise ValueError('BK build profile does not match the requested profile')
    if len(board.data.get('variants', [])) > 1 and identity.get('variant') != variant:
        raise ValueError('BK build variant does not match the requested variant; rebuild first')
    if identity["version"] != version or identity["all_app_sha256"] != sha256(application):
        raise ValueError("BK build identity does not match the flash image")
    full_version = f'{version}+build.{identity["build_id"]}'
    if (not str(identity['build_id']).isdigit() or
            identity.get('build_version') != full_version):
        raise ValueError('BK build version is invalid')
    if full_version.encode() not in ap_elf.read_bytes():
        raise ValueError("BK AP ELF does not contain the packaged build ID")
    flash_name = f'{board.id}-{full_version}-all-app.bin'
    ota_name = f'{board.id}-{full_version}-app_pack.rbl'
    ota = None
    if not version.startswith('1.'):
        if identity.get('board_id') != board.id or identity.get('ota_sha256') != sha256(ota_image):
            raise ValueError('BK OTA image does not match the finalized board and build')
        cmake = (project_dir / 'ap/CMakeLists.txt').read_text()
        model = re.search(r'(?m)^set\(XIAOTAI_BOARD_MODEL "([^"]+)"\)', cmake)
        if not model:
            raise ValueError('missing BK board model')
        ota_name = f'{board.id}-{full_version}-ota.bin'
        ota = dict(path=ota_name, size=ota_image.stat().st_size, sha256=identity['ota_sha256'],
                   firmware_version=version, build_number=int(identity['build_id']),
                   board_model=model[1], chip_model=target.upper(), firmware_family='xiaotai')
        existing = output_dir / ota_name
        if existing.exists() and sha256(existing) != ota['sha256']:
            raise ValueError('versioned OTA file already exists with different contents')
    zip_path = output_dir / f"{board.id}-{full_version}-validation.zip"

    source_commit = git_output(root, "rev-parse", "HEAD")
    source_dirty = bool(git_output(root, "status", "--porcelain"))
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        add_file(archive, application, flash_name, records)
        add_file(archive, ota_image, ota_name, records)
        add_file(archive, ap_elf, f"symbols/{target}_ap.elf", records)
        add_file(archive, cp_elf, f"symbols/{target}_cp.elf", records)
        add_file(archive, package_dir / "build_summary.txt", "build_summary.txt", records)
        add_file(archive, partition_dir / "bk_package.json", "partitions/bk_package.json", records)
        add_file(archive, partition_dir / "partitions.json", "partitions/partitions.json", records)
        add_file(archive, identity_file, "build_identity.json", records)

        manifest = {
            "schema_version": 1,
            "board_id": board.id,
            "project_version": full_version,
            "build_id": identity["build_id"],
            "build_profile": build_profile,
            "variant": variant,
            "purpose": identity.get('purpose', ''),
            "platform": "beken",
            "target": target,
            "verification_status": verification_status,
            "source_commit": source_commit,
            "source_worktree_dirty": source_dirty,
            "generated_at": datetime.now(timezone.utc).isoformat(),
            "sdk": {
                "name": board.data["sdk"]["name"],
                "version": board.data["sdk"]["version"],
            },
            "application": {
                "path": flash_name,
                "size_bytes": application.stat().st_size,
                "sha256": sha256(application),
                "flash_offset": "0x00000000",
            },
            "ota_image": {
                "path": ota_name,
                "size_bytes": ota_image.stat().st_size,
                "sha256": sha256(ota_image),
            },
            "files": records,
        }
        if ota:
            manifest["ota"] = ota
        archive.writestr(
            "MANIFEST.json",
            json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        )
        archive.writestr(
            "README.md",
            "XiaoTai BK7258 validation firmware\n"
            f"Board: {board.data['vendor']} {board.data['model']}\n"
            f"Version: {full_version}\n"
            f"Build: {identity['build_id']}\n"
            f"Status: {verification_readme_status(verification_status)}\n\n"
            f"Flash {flash_name} at offset 0x00000000 with the "
            f"board vendor's {target.upper()} downloader. Preserve RF calibration and "
            f"factory-data partitions. {ota_name} is the OTA image, not the "
            "initial full-flash image.\n\n"
            "Both AP and CP ELF files are included for crash symbolization.\n",
        )
    shutil.copyfile(application, output_dir / flash_name)
    shutil.copyfile(ota_image, output_dir / ota_name)
    (output_dir / 'README.md').write_text(
        '# BK7258 firmware\n\n'
        f'Version: `{full_version}`\n\n'
        f'Profile: `{build_profile}`\n\n'
        f'Purpose: {identity.get("purpose", "")}\n\n'
        f'Status: {verification_readme_status(verification_status)}\n\n'
        f'Flash file: [{flash_name}]({flash_name}) at `0x00000000`.\n\n'
        f'SHA-256: `{sha256(application)}`\n\n'
        f'Original SDK image: `{application.resolve()}`. Files here are copies.\n',
        encoding='utf-8')
    return zip_path


def package_boards(root: Path, destinations: list[tuple[Board, Path]],
                   args: argparse.Namespace) -> list[Path]:
    artifacts = []
    for board, output_dir in destinations:
        if board.data["platform"] == "linux":
            raise ValueError(f"{board.id}: package the Linux application with tools/build_linux.py --package")
        output_dir.mkdir(parents=True, exist_ok=True)
        if board.data["platform"] == "esp-idf":
            package = package_board(root, board.project_path(root), output_dir, board.id,
                                    verification_status=args.verification_status)
            artifacts.extend((package, merge_package(package)))
        else:
            package = package_beken(root, board, output_dir, args.beken_build_profile,
                                    args.verification_status, variant=args.variant)
            artifacts.append(package)
        with zipfile.ZipFile(package) as bundle:
            manifest = json.loads(bundle.read("MANIFEST.json"))
        ota = manifest.get("ota")
        if ota:
            artifacts.append(output_dir / ota["path"])
        if board.data["platform"] == "beken" and "application" in manifest:
            artifacts.append(output_dir / manifest["application"]["path"])
    for directory in {path.parent for path in artifacts}:
        sums = "".join(f"{sha256(path)}  {path.name}\n"
                       for path in artifacts if path.parent == directory)
        (directory / "SHA256SUMS").write_text(sums, encoding="utf-8")
    return artifacts


def package_candidates(root: Path, boards: list[Board], selected: list[Board],
                       args: argparse.Namespace) -> list[Path]:
    delivery = root / "output/validation"
    local = root / ".local"
    history = local / "firmware-history"
    for directory in (delivery, local, history):
        if not directory.resolve().is_relative_to(root):
            raise ValueError(f"firmware package location leaves the repository: {directory}")

    local.mkdir(exist_ok=True)
    with (local / "firmware-packaging.lock").open("a") as lock:
        lock_exclusive(lock)
        with tempfile.TemporaryDirectory(prefix="firmware-packaging-", dir=local) as temp:
            staging = Path(temp)
            destinations = [
                (board, staging / f"{read_board_version(root, board.id)}-candidate" / board.id)
                for board in selected
            ]
            artifacts = package_boards(root, destinations, args)
            candidates = sorted({directory.parent for _, directory in destinations})
            for staged in candidates:
                current = delivery / staged.name
                if current.is_symlink():
                    raise ValueError(f"refusing to replace a linked firmware candidate: {current}")
                for board in boards:
                    previous = current / board.id
                    replacement = staged / board.id
                    if not replacement.exists() and previous.is_dir() and not previous.is_symlink():
                        shutil.copytree(previous, replacement, symlinks=True)
            for artifact in artifacts:
                previous = delivery / artifact.relative_to(staging)
                if (artifact.suffix != ".zip" and previous.is_file()
                        and sha256(artifact) != sha256(previous)):
                    raise ValueError(f"firmware image identity already exists with different content: {previous}")

            delivery.mkdir(parents=True, exist_ok=True)
            for staged in candidates:
                current = delivery / staged.name
                archive = None
                if current.exists():
                    history.mkdir(exist_ok=True)
                    archive = Path(tempfile.mkdtemp(prefix=f"{staged.name}-", dir=history))
                    try:
                        current.rename(archive)
                    except OSError:
                        archive.rmdir()
                        raise
                try:
                    staged.rename(current)
                except OSError:
                    if archive is not None:
                        archive.rename(current)
                    raise
                if archive is not None:
                    print(f"Previous firmware delivery archived: {archive}", file=sys.stderr)
            return [delivery / artifact.relative_to(staging) for artifact in artifacts]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--output",
        help="explicit export directory; defaults to output/validation/<version>-candidate/<board-id>",
    )
    parser.add_argument(
        "--board",
        help="package one firmware image or all image targets (Linux application bundles are separate)",
    )
    parser.add_argument(
        '--variant', help='package one explicit board variant; defaults to its manifest default',
    )
    parser.add_argument(
        "--beken-build-profile",
        choices=("release", "development"),
        default="development",
        help="Beken artifact tree to package (default: development; release is for online delivery)",
    )
    parser.add_argument(
        "--verification-status",
        choices=VERIFICATION_STATUSES,
        default="BUILD_VERIFIED_HIL_PENDING",
        help="artifact verification evidence recorded in the package manifest",
    )
    args = parser.parse_args()
    if args.variant and not args.board:
        parser.error('--variant requires --board')

    root = Path(__file__).resolve().parents[1]
    boards = load_boards(root)
    if args.board:
        target = find_board(boards, args.board)
        if target.data["platform"] == "linux":
            parser.error(f"{target.id}: package the Linux application with tools/build_linux.py --package")
        selected = [target]
    else:
        selected = [board for board in boards if board.data["platform"] != "linux"]
    try:
        if args.output:
            output = (root / args.output).resolve()
            artifacts = package_boards(root, [(board, output) for board in selected], args)
        else:
            artifacts = package_candidates(root, boards, selected, args)
    except FileNotFoundError as exc:
        selection = f"--board {selected[0].id}" if args.board else "--all"
        variant = f" --variant {args.variant}" if args.variant else ""
        profile = " --release" if args.beken_build_profile == "release" else ""
        parser.exit(1, f"{parser.prog}: {exc}\n"
                    f"Build the selected firmware first: python3 tools/build.py {selection}{variant}{profile}\n")
    except subprocess.CalledProcessError as exc:
        parser.exit(1, f"{parser.prog}: ESP image merge failed (exit {exc.returncode})\n"
                    f"{exc.stderr or exc.stdout or 'esptool failed'}\n")
    for path in artifacts:
        print(path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
