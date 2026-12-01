#!/usr/bin/env python3
"""Create self-contained ESP-IDF validation bundles from completed builds."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import tempfile
import subprocess
import zipfile

import p4_factory
from datetime import datetime, timezone
from pathlib import Path

from esp_image_identity import check_s3_slots, validate_application
from merge_esp_firmware import merge_package

VERIFICATION_STATUSES = (
    "BUILD_VERIFIED_HIL_PENDING",
    "HIL_VERIFIED",
)


def verification_readme_status(status: str) -> str:
    descriptions = {
        "BUILD_VERIFIED_HIL_PENDING":
            "build verified; this exact artifact still requires HIL.",
        "HIL_VERIFIED":
            "build and hardware-in-the-loop verification passed.",
    }
    try:
        return descriptions[status]
    except KeyError as exc:
        raise ValueError(f"unsupported verification status: {status}") from exc




def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def git_output(root: Path, *args: str) -> str:
    return subprocess.check_output(
        ["git", *args], cwd=root, text=True, stderr=subprocess.DEVNULL
    ).strip()


def add_file(
    archive: zipfile.ZipFile,
    source: Path,
    archive_name: str,
    records: list[dict[str, object]],
) -> None:
    archive.write(source, archive_name)
    records.append(
        {
            "path": archive_name,
            "size_bytes": source.stat().st_size,
            "sha256": sha256(source),
        }
    )


def package_board(
    root: Path,
    project_dir: Path,
    output_dir: Path,
    board_id: str | None = None,
    verification_status: str = "BUILD_VERIFIED_HIL_PENDING",
) -> Path:
    status_text = verification_readme_status(verification_status)
    build_dir = project_dir / "build"
    flasher_path = build_dir / "flasher_args.json"
    description_path = build_dir / "project_description.json"
    flasher = json.loads(flasher_path.read_text(encoding="utf-8"))
    description = json.loads(description_path.read_text(encoding="utf-8"))
    board_id = board_id or project_dir.name
    version = description["project_version"]
    app_path = build_dir / flasher["app"]["file"]
    elf_path = build_dir / description["app_elf"]
    chip = flasher["extra_esptool_args"]["chip"]
    identity = validate_application(project_dir, app_path, elf_path, description, chip)
    if flasher["app"]["file"] not in flasher["flash_files"].values():
        raise ValueError("validated application is missing from flash files")
    factory = p4_factory.required(description['project_name'], version)
    inputs = {name: build_dir / name for name in flasher["flash_files"].values()}
    if factory:
        p4_factory.check_cpu(elf_path)
        p4_factory.check_layout(flasher, lambda name: inputs[name].read_bytes())
    check_s3_slots(flasher, lambda name: inputs[name].read_bytes(), version)
    ota = None
    if not version.startswith('1.'):
        product_version, number = version.split('+build.')
        cmake = project_dir / 'components/starter_runtime/CMakeLists.txt'
        model = re.search(r'(?m)^set\(XIAOTAI_BOARD_MODEL "([^"]+)"\)', cmake.read_text())
        if not model:
            raise ValueError('missing board model in build configuration')
        ota = {'path': f'{board_id}-{version}-ota.bin', 'size': app_path.stat().st_size,
               'sha256': sha256(app_path), 'firmware_version': product_version,
               'build_number': int(number), 'board_model': model[1], 'firmware_family': 'xiaotai',
               'chip_model': {'esp32p4': 'ESP32-P4', 'esp32s3': 'ESP32-S3'}[chip]}
        target = output_dir / ota['path']
        if target.exists() and sha256(target) != ota['sha256']:
            raise ValueError('OTA image identity already exists with different content')
    zip_path = output_dir / f"{board_id}-{version}-validation.zip"
    files: list[dict[str, object]] = []

    source_commit = git_output(root, "rev-parse", "HEAD")
    source_dirty = bool(git_output(root, "status", "--porcelain"))
    flash_files = [
        {"offset": offset, "file": relative}
        for offset, relative in sorted(
            flasher["flash_files"].items(), key=lambda item: int(item[0], 16)
        )
    ]
    flash_command = "esptool.py --chip {chip} write_flash {settings} {files}".format(
        chip=flasher["extra_esptool_args"]["chip"],
        settings=" ".join(flasher.get('write_flash_args', [])),
        files=" ".join(f"{item['offset']} {item['file']}" for item in flash_files),
    )

    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for item in flash_files:
            relative = item["file"]
            add_file(archive, inputs[relative], relative, files)
        if factory:
            args = [' '.join(flasher['write_flash_args'])]
            args.extend(f"{item['offset']} {item['file']}" for item in flash_files)
            for name, content in [('flasher_args.json', json.dumps(flasher, indent=2)),
                                  ('flash_args', '\n'.join(args))]:
                data = (content + '\n').encode()
                archive.writestr(name, data)
                files.append({'path': name, 'size_bytes': len(data),
                              'sha256': hashlib.sha256(data).hexdigest()})
        else:
            add_file(archive, flasher_path, "flasher_args.json", files)
            add_file(archive, build_dir / "flash_args", "flash_args", files)
        add_file(archive, elf_path, elf_path.name, files)

        manifest = {
            "schema_version": 1,
            "board_id": board_id,
            "project_version": version,
            "verification_status": verification_status,
            "image_identity": identity,
            # ESP-IDF does not record a build commit in its image. The current
            # checkout is packaging context, never evidence of build provenance.
            "source_commit": None,
            "source_worktree_dirty": None,
            "packaging_source_commit": source_commit,
            "packaging_worktree_dirty": source_dirty,
            "generated_at": datetime.now(timezone.utc).isoformat(),
            "application": {
                "path": flasher["app"]["file"],
                "size_bytes": app_path.stat().st_size,
                "sha256": sha256(app_path),
            },
            "flash_files": flash_files,
            "flash_command": flash_command,
            "files": files,
        }
        if ota:
            manifest["ota"] = ota
        archive.writestr(
            "MANIFEST.json",
            json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        )
        archive.writestr(
            "README.txt",
            "XiaoTai ESP-IDF validation firmware\n"
            f"Board: {board_id}\nVersion: {version}\n"
            f"Status: {status_text}\n"
            "Build source commit: not recorded by the native ESP-IDF image.\n\n"
            "Run from this extracted directory:\n"
            f"  {flash_command}\n\n"
            "Web flashing: use every BIN at its MANIFEST.json flash_files offset.\n"
            "An application BIN alone is not a full image. Do not write it at 0x0.\n"
            f"The sibling {board_id}-{version}-merged.bin is a single-file alternative,\n"
            "flashed at 0x0. It overwrites gaps, including NVS (Wi-Fi/binding data).\n"
            "Use split files without whole-chip erase to leave unwritten data regions intact;\n"
            "configuration compatibility still depends on the firmware and partition layout.\n\n"
            "The ELF is included for crash-address symbolization.\n",
        )
    if ota:
        with tempfile.TemporaryDirectory(dir=output_dir) as temporary:
            candidate = Path(temporary) / target.name
            candidate.write_bytes(app_path.read_bytes())
            if sha256(candidate) != ota['sha256']:
                raise ValueError('application changed during packaging')
            try:
                os.link(candidate, target)
            except FileExistsError:
                if sha256(target) != ota['sha256']:
                    raise ValueError('conflicting OTA image with the same identity')
    return zip_path


def esp_artifacts(package):
    artifacts = [package, merge_package(package)]
    with zipfile.ZipFile(package) as archive:
        ota = json.loads(archive.read('MANIFEST.json')).get('ota')
    if ota:
        artifacts.append(package.parent / ota['path'])
    return artifacts


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "projects", nargs="+", help="ESP-IDF project directories relative to repo root"
    )
    parser.add_argument("--output", default="output/validation")
    parser.add_argument("--verification-status", choices=VERIFICATION_STATUSES,
                        default="BUILD_VERIFIED_HIL_PENDING")
    args = parser.parse_args()

    root = Path(__file__).resolve().parents[1]
    output_dir = (root / args.output).resolve()
    output_dir.mkdir(parents=True, exist_ok=True)
    archives = [
        package_board(root, (root / project).resolve(), output_dir,
                      verification_status=args.verification_status)
        for project in args.projects
    ]
    artifacts = [artifact for package in archives for artifact in esp_artifacts(package)]
    sums = "".join(f"{sha256(path)}  {path.name}\n" for path in artifacts)
    (output_dir / "SHA256SUMS").write_text(sums, encoding="utf-8")
    for path in artifacts:
        print(path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
