"""Create self-contained ESP-IDF validation bundles from completed builds."""

from __future__ import annotations

import hashlib
import json
import os
import re
import tempfile
import subprocess
import zipfile

from firmware import p4_factory
from datetime import datetime, timezone
from pathlib import Path

from firmware.esp_image_identity import (check_generated_layout, check_s3_slots, validate_application,
                                        validate_generated_application)
from firmware.firmware_version import require_build_identity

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


def _verify_receipt(root, board, product, variant, build):
    import build_3_0 as builder

    path = build / builder.RECEIPT
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"missing regular {builder.RECEIPT}; rebuild the selected board")
    receipt = builder.validation_metadata(path)
    if "ota_validation" in receipt:
        raise ValueError("isolated OTA validation is not a packaging identity")
    if not product.resolve().is_relative_to((root / "products").resolve()):
        raise ValueError("expected a repository product manifest")
    fresh = build.parent if receipt.get("isolated_output") is True else None
    expected = builder.validation_source(root, board.manifest_path, product, fresh_out=fresh,
                                         staged=builder._staged_paths(fresh) if fresh else ())
    if expected["dirty"] or receipt.get("dirty") is not False:
        raise ValueError("dirty source or build receipt")
    for key, value in expected.items():
        if type(receipt.get(key)) is not type(value) or receipt[key] != value:
            raise ValueError(f"stale or mismatched build receipt: {key}")
    if receipt["board_id"] != board.id or receipt["chip"] != board.data["target"]:
        raise ValueError("board/target mismatch")
    if receipt["variant"] != variant:
        raise ValueError("variant mismatch")
    version = receipt["firmware_version"]
    if not version.startswith("3.") or receipt["build_number"] <= 0:
        raise ValueError("expected a 3.x release with an allocated +build.N")
    identity = f"{version}+build.{receipt['build_number']}"
    require_build_identity(identity)
    if (receipt.get("sdk_version") != "v6.1.1" or
            board.data["sdk"]["version"] not in ("6.1", "6.1.1")):
        raise ValueError("unexpected SDK version")
    description, flasher, files = builder.validation_artifacts(build.parent, receipt["chip"])
    if files != receipt.get("files"):
        raise ValueError("stale artifact: receipt hashes differ")
    return receipt, identity, description, flasher


def package_generated(root, board, product, variant, build_dir, output_dir, verification_status):
    """Schema 2 is validation only. Never export a full flash plan or cloud OTA candidate."""
    import build_3_0 as builder

    status = verification_readme_status(verification_status)
    build = build_dir.resolve()
    if build.name != "build" or build_dir.is_symlink():
        raise ValueError("--build-dir must name the selected --out/build directory")
    project = build.parent / "project"
    receipt, version, description, flasher = _verify_receipt(root, board, product, variant, build)
    identity = validate_generated_application(project, build, description, receipt)
    app = build / description["app_bin"]
    elf = build / description["app_elf"]
    standalone = builder.gen.standalone(board.data, board.manifest_path, product, root)
    profile = root / "firmware/esp-idf" / builder.PROFILES[receipt["chip"]]
    slot = check_generated_layout(project, build, board.data, profile, standalone, flasher, app.stat().st_size)
    manifest = {
        "schema_version": 2, "board_id": board.id, "product_id": receipt["product"],
        "variant": variant, "project_version": version, "build_number": receipt["build_number"],
        "image_identity": identity, "sdk_version": receipt["sdk_version"],
        "source_commit": receipt["source_commit"], "source_worktree_dirty": receipt["dirty"],
        "verification_status": verification_status, "delivery": "application-only",
        "build_slot": slot, "build_inputs": receipt["files"], "files": [],
    }
    output_dir.mkdir(exist_ok=True, parents=True)
    target = output_dir / f"{board.id}-{version}-validation.zip"
    with tempfile.TemporaryDirectory(dir=output_dir) as tmp:
        candidate = Path(tmp) / target.name
        with zipfile.ZipFile(candidate, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            for path in (app, elf):
                payload = path.read_bytes()
                digest = hashlib.sha256(payload).hexdigest()
                if digest != receipt["files"]["build/" + path.name]:
                    raise ValueError("artifact changed during packaging")
                archive.writestr(path.name, payload)
                manifest["files"].append(dict(path=path.name, size_bytes=len(payload), sha256=digest))
            archive.writestr("MANIFEST.json", json.dumps(manifest, indent=2) + "\n")
            archive.writestr("README.txt",
                f"Internal validation only: {board.id} {variant} {version}\nStatus: {status}\n"
                "Application and symbols only. Not a merged image or an OTA release.\n"
                "Never flash at 0x0. Check the actual board partition table and active slot first.\n")
        if target.exists():
            with zipfile.ZipFile(target) as old:
                if json.loads(old.read("MANIFEST.json")) != manifest:
                    raise ValueError("validation identity already exists with different content")
        candidate.replace(target)
    return target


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
        model = re.search(r'(?m)^set\(XIAOTAI_BOARD_MODEL "([^"]+)"\)', cmake.read_text(encoding="utf-8"))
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
