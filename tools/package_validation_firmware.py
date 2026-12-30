#!/usr/bin/env python3
"""Package registered firmware images for hardware validation."""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from datetime import datetime, timezone
from pathlib import Path

from firmware.board_registry import (
    Board, COMPANION, beken_build_dir, find_board, load_boards,
)
from firmware.esp_validation_package import (add_file, git_output, package_board, package_generated, sha256,
                                    VERIFICATION_STATUSES, verification_readme_status)
from firmware.firmware_version import (
    BK7258_BASELINES, FirmwareVersion, lock_exclusive, read_board_version, read_repo_version,
)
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


def _parse_c_macro_str(header_text: str, name: str) -> str | None:
    match = re.search(rf'(?m)^#define\s+{re.escape(name)}\s+"([^"]*)"\s*$', header_text)
    return match.group(1) if match else None


def _parse_c_macro_uint(header_text: str, name: str) -> int | None:
    match = re.search(rf"(?m)^#define\s+{re.escape(name)}\s+([0-9]+)[uU]?\s*$", header_text)
    return int(match.group(1)) if match else None


def _expected_beken_v2_sig(project_dir: Path, board_path: Path, product_path: Path,
                           variant: str) -> str | None:
    renderer_path = project_dir / "tools/render_kconfig.py"
    base_ap = project_dir / "ap/config/bk7258_ap/config"
    base_cp = project_dir / "cp/config/bk7258/config"
    if not (renderer_path.is_file() and base_ap.is_file() and base_cp.is_file()
            and board_path.is_file() and product_path.is_file()):
        return None
    spec = importlib.util.spec_from_file_location("_xiaotai_render_kconfig", renderer_path)
    if spec is None or spec.loader is None:
        return None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    with tempfile.TemporaryDirectory(prefix="xiaotai-sig-") as tmp:
        tmp_dir = Path(tmp)
        out_ap = tmp_dir / "ap.config"
        out_cp = tmp_dir / "cp.config"
        module.render(board_path, base_ap, base_cp, out_ap, out_cp)
        return module.compute_build_signature(
            board_path,
            product_path,
            variant,
            ap_cfg=out_ap,
            cp_cfg=out_cp,
            discovery_url=os.environ.get("XIAOTAI_DISCOVERY_URL", ""),
        )


def _package_beken_v2(root: Path, board: Board, output_dir: Path,
                      build_profile: str = "development",
                      verification_status: str = "BUILD_VERIFIED_HIL_PENDING",
                      variant: str | None = None,
                      product: Path | None = None) -> Path:
    if build_profile not in ("release", "development"):
        raise ValueError(f"unsupported Beken build profile: {build_profile}")
    project_dir = board.project_path(root)
    target = board.data["target"]
    variant = variant or board.default_variant()
    if not board.has_variant(variant):
        raise ValueError(f"{board.id}: unknown variant {variant}")
    product_path = Path(product) if product is not None else Path(COMPANION)
    if product is not None:
        product_file = product_path if product_path.is_absolute() else (root / product_path)
        if not product_file.is_file():
            raise FileNotFoundError(f"product manifest not found: {product_path}")
        try:
            product_path = product_file.resolve().relative_to(root.resolve())
        except ValueError as exc:
            raise ValueError(f"product manifest must reside inside repository: {product_path}") from exc
    product_id = product_path.parent.name
    work_dir = beken_build_dir(root, board, variant, product_path)
    out_dir = work_dir / "out"
    generated_dir = work_dir / "generated"

    version, build_number = read_repo_version(root)
    application = out_dir / "all-app.bin"
    ota_image = out_dir / "app_pack.rbl"
    ap_elf = out_dir / "ap.elf"
    cp_elf = out_dir / "cp.elf"
    product_header = generated_dir / "xiaotai_product_config.h"
    out_sig_file = out_dir / ".xiaotai_build_sig"
    gen_sig_file = generated_dir / ".xiaotai_build_sig"
    required = (application, ota_image, ap_elf, cp_elf, product_header, out_sig_file, gen_sig_file)
    missing = [str(path) for path in required if not path.is_file()]
    if missing:
        raise FileNotFoundError("missing Beken v2 build artifacts: " + ", ".join(missing))

    out_sig = out_sig_file.read_text(encoding="utf-8").strip()
    gen_sig = gen_sig_file.read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"[0-9a-f]{64}", out_sig) or not re.fullmatch(r"[0-9a-f]{64}", gen_sig):
        raise ValueError("BK v2 build signature is malformed")
    if out_sig != gen_sig:
        raise ValueError("BK v2 build signature mismatch between out and generated directories")
    expected_sig = _expected_beken_v2_sig(project_dir, board.manifest_path, root / product_path, variant)
    if expected_sig is not None and out_sig != expected_sig:
        raise ValueError("BK v2 build signature does not match current board/product/variant configuration")

    header_text = product_header.read_text(encoding="utf-8")
    header_board = _parse_c_macro_str(header_text, "XIAOTAI_BOARD_ID")
    header_product = _parse_c_macro_str(header_text, "XIAOTAI_PRODUCT_ID")
    header_version = _parse_c_macro_str(header_text, "XIAOTAI_FIRMWARE_VERSION")
    header_build = _parse_c_macro_uint(header_text, "XIAOTAI_FIRMWARE_BUILD")
    if (header_board != board.id
            or header_product != product_id
            or header_version != version
            or (header_build is not None and header_build != build_number)):
        raise ValueError(
            "BK v2 generated configuration does not match the selected board, product, and VERSION"
        )

    ap_elf_bytes = ap_elf.read_bytes()
    if (board.id.encode() not in ap_elf_bytes
            or product_id.encode() not in ap_elf_bytes
            or version.encode() not in ap_elf_bytes):
        raise ValueError("BK v2 AP ELF does not contain the expected board, product, or 3.0 firmware version")

    app_digest = sha256(application)
    ota_digest = sha256(ota_image)
    ap_elf_digest = sha256(ap_elf)
    cp_elf_digest = sha256(cp_elf)

    # Verify out/ flash, OTA, and ELF artifacts match the build's own staged outputs
    # or explicit build_identity.json provenance so foreign/stale OTA files cannot slip in.
    staged_root = out_dir / ".build" / target / project_dir.name
    if not (staged_root / "package").is_dir() and (out_dir / ".build/package").is_dir():
        staged_root = out_dir / ".build"
    staged_pkg = staged_root / "package"
    staged_ap_elf = staged_root / f"{target}_ap" / "app.elf"
    staged_cp_elf = staged_root / target / "app.elf"
    identity_file = out_dir / "build_identity.json"
    has_staged_pkg = (staged_pkg / "all-app.bin").is_file() and (staged_pkg / "app_pack.rbl").is_file()
    if not has_staged_pkg and not identity_file.is_file():
        raise ValueError(
            "BK v2 build provenance missing: expected staged .build package outputs or build_identity.json"
        )
    if has_staged_pkg:
        if sha256(staged_pkg / "all-app.bin") != app_digest:
            raise ValueError("BK v2 all-app.bin does not match staged build output")
        if sha256(staged_pkg / "app_pack.rbl") != ota_digest:
            raise ValueError("BK v2 OTA artifact app_pack.rbl does not match staged build output")
        if staged_ap_elf.is_file() and sha256(staged_ap_elf) != ap_elf_digest:
            raise ValueError("BK v2 ap.elf does not match staged build output")
        if staged_cp_elf.is_file() and sha256(staged_cp_elf) != cp_elf_digest:
            raise ValueError("BK v2 cp.elf does not match staged build output")
    identity_data = None
    if identity_file.is_file():
        identity_data = json.loads(identity_file.read_text(encoding="utf-8"))
        if (identity_data.get("board_id") != board.id
                or identity_data.get("product_id", product_id) != product_id
                or identity_data.get("variant", variant) != variant
                or identity_data.get("build_sig") != out_sig
                or identity_data.get("build_profile") != build_profile
                or identity_data.get("all_app_sha256") != app_digest
                or identity_data.get("ota_sha256") != ota_digest):
            raise ValueError("BK v2 build_identity.json does not match packaged board, profile, or OTA image")
    if build_profile == "release":
        if build_number == 0 or version.endswith("-dev") or identity_data is None:
            raise ValueError(
                "BK v2 release profile requires a non-dev VERSION and verified release build_identity.json"
            )

    full_version = version if build_number == 0 else f"{version}+build.{build_number}"
    flash_name = f"{board.id}-{full_version}-all-app.bin"
    ota_name = f"{board.id}-{full_version}-ota.bin"
    existing = output_dir / ota_name
    if existing.exists() and sha256(existing) != ota_digest:
        raise ValueError("versioned OTA file already exists with different contents")
    ota = dict(
        path=ota_name,
        size=ota_image.stat().st_size,
        sha256=ota_digest,
        firmware_version=version,
        build_number=build_number,
        board_model=board.id,
        chip_model=target.upper(),
        firmware_family="xiaotai",
    )
    zip_path = output_dir / f"{board.id}-{full_version}-validation.zip"
    records: list[dict[str, object]] = []
    source_commit = git_output(root, "rev-parse", "HEAD")
    source_dirty = bool(git_output(root, "status", "--porcelain"))
    output_dir.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        add_file(archive, application, flash_name, records)
        add_file(archive, ota_image, ota_name, records)
        add_file(archive, ap_elf, f"symbols/{target}_ap.elf", records)
        add_file(archive, cp_elf, f"symbols/{target}_cp.elf", records)
        add_file(archive, product_header, "generated/xiaotai_product_config.h", records)
        managed_header = generated_dir / "xiaotai_sdk_managed.h"
        if managed_header.is_file():
            add_file(archive, managed_header, "generated/xiaotai_sdk_managed.h", records)
        for name, dst in (("ap.bin", f"images/{target}_ap.bin"), ("cp.bin", f"images/{target}_cp.bin")):
            candidate = out_dir / name
            if candidate.is_file():
                add_file(archive, candidate, dst, records)

        manifest: dict[str, object] = {
            "schema_version": 1,
            "board_schema_version": 2,
            "board_id": board.id,
            "product_id": product_id,
            "project_version": full_version,
            "firmware_version": version,
            "build_id": str(build_number),
            "build_sig": out_sig,
            "build_profile": build_profile,
            "variant": variant,
            "purpose": "",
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
                "sha256": app_digest,
                "flash_offset": "0x00000000",
            },
            "ota_image": {
                "path": ota_name,
                "size_bytes": ota_image.stat().st_size,
                "sha256": ota_digest,
            },
            "ota": ota,
            "files": records,
        }
        baseline = BK7258_BASELINES.get(board.id)
        if baseline:
            manifest["migration_baseline"] = {"version": baseline[0], "build_number": baseline[1]}
        archive.writestr(
            "MANIFEST.json",
            json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        )
        archive.writestr(
            "README.md",
            "XiaoTai BK7258 3.0 validation firmware\n"
            f"Board: {board.data['vendor']} {board.data['model']}\n"
            f"Product: {product_path.parent.name}\n"
            f"Version: {full_version}\n"
            f"Build: {build_number}\n"
            f"Status: {verification_readme_status(verification_status)}\n\n"
            f"Flash {flash_name} at offset 0x00000000 with the "
            f"board vendor's {target.upper()} downloader. Preserve RF calibration and "
            f"factory-data partitions. {ota_name} is the OTA image, not the "
            "initial full-flash image.\n\n"
            "Both AP and CP ELF files are included for crash symbolization.\n",
        )
    shutil.copyfile(application, output_dir / flash_name)
    shutil.copyfile(ota_image, output_dir / ota_name)
    (output_dir / "README.md").write_text(
        "# BK7258 firmware\n\n"
        f"Version: `{full_version}`\n\n"
        f"Profile: `{build_profile}`\n\n"
        f"Product: `{product_path.parent.name}`\n\n"
        f"Status: {verification_readme_status(verification_status)}\n\n"
        f"Flash file: [{flash_name}]({flash_name}) at `0x00000000`.\n\n"
        f"SHA-256: `{sha256(application)}`\n\n"
        f"Original SDK image: `{application.resolve()}`. Files here are copies.\n",
        encoding="utf-8",
    )
    return zip_path


def package_beken(root: Path, board: Board, output_dir: Path,
                  build_profile: str = "development",
                  verification_status: str = "BUILD_VERIFIED_HIL_PENDING",
                  variant: str | None = None,
                  product: Path | None = None) -> Path:
    if board.data.get("schema_version") == 2:
        return _package_beken_v2(
            root, board, output_dir, build_profile, verification_status, variant=variant, product=product
        )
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
        cmake = (project_dir / 'ap/CMakeLists.txt').read_text(encoding="utf-8")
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


class PackageSelectionError(ValueError):
    """Reject incomplete selections before creating any delivery or staging files."""


IMAGE_PLATFORMS = {"esp-idf", "beken"}


def require_image_target(board: Board) -> None:
    platform = board.data["platform"]
    if platform == "linux":
        raise PackageSelectionError(f"{board.id}: package the Linux application with tools/build_linux.py --package")
    if platform == "byle":
        raise PackageSelectionError(f"{board.id}: Byle supports diagnostic linking only, no firmware image")
    if platform not in IMAGE_PLATFORMS:
        raise PackageSelectionError(f"{board.id}: unsupported firmware image platform {platform}")


def generated_esp(board: Board) -> bool:
    return board.data["platform"] == "esp-idf" and board.data.get("schema_version") == 2


def esp_build_dir(selected: list[Board], args: argparse.Namespace) -> Path | None:
    # Both direct export and candidate staging must validate the entire selection before writing.
    for board in selected:
        require_image_target(board)
    build_dir = getattr(args, "build_dir", None)
    generated = any(map(generated_esp, selected))
    if generated and (len(selected) != 1 or build_dir is None):
        raise PackageSelectionError("ESP schema 2 requires one --board and explicit --build-dir <out>/build")
    if build_dir is not None and not generated:
        raise PackageSelectionError("--build-dir is only supported for ESP schema 2")
    return build_dir


def package_boards(root: Path, destinations: list[tuple[Board, Path]],
                   args: argparse.Namespace) -> list[Path]:
    artifacts = []
    build_dir = esp_build_dir([board for board, _ in destinations], args)
    for board, output_dir in destinations:
        if build_dir is not None:
            package = package_generated(root, board, root / (args.product or COMPANION),
                                        args.variant or board.default_variant(), build_dir, output_dir,
                                        args.verification_status)
            artifacts.append(package)
            continue
        output_dir.mkdir(parents=True, exist_ok=True)
        if board.data["platform"] == "esp-idf":
            package = package_board(root, board.project_path(root), output_dir, board.id,
                                    verification_status=args.verification_status)
            artifacts.extend((package, merge_package(package)))
        elif board.data["platform"] == "beken":
            kwargs: dict[str, object] = {"variant": args.variant}
            if getattr(args, "product", None) is not None:
                kwargs["product"] = args.product
            package = package_beken(root, board, output_dir, args.beken_build_profile,
                                    args.verification_status, **kwargs)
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
    esp_build_dir(selected, args)
    delivery = root / "output/validation"
    local = root / ".local"
    history = local / "firmware-history"
    for directory in (delivery, local, history):
        if not directory.resolve().is_relative_to(root):
            raise ValueError(f"firmware package location leaves the repository: {directory}")

    local.mkdir(exist_ok=True)
    with (local / "firmware-packaging.lock").open("a", encoding="utf-8") as lock:
        lock_exclusive(lock)
        with tempfile.TemporaryDirectory(prefix="firmware-packaging-", dir=local) as temp:
            staging = Path(temp)
            destinations = [
                (
                    board,
                    staging
                    / f"{read_repo_version(root)[0] if board.data.get('schema_version') == 2 else read_board_version(root, board.id)}-candidate"
                    / board.id,
                )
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
                if not current.exists():
                    staged.rename(current)
                    continue

                history.mkdir(exist_ok=True)
                backup_root = Path(tempfile.mkdtemp(prefix=f"{staged.name}-", dir=local))
                backup = backup_root / "backup"
                archive = history / backup_root.name
                try:
                    # Windows requires a nonexistent rename target, even for directories.
                    current.rename(backup)
                    previous = backup
                    try:
                        backup.rename(archive)
                        previous = archive
                        staged.rename(current)
                    except OSError:
                        previous.rename(current)
                        raise
                finally:
                    # Never delete the old delivery if rollback itself failed.
                    if not backup.exists():
                        backup_root.rmdir()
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
        help="package one supported ESP-IDF or Beken image target, or all image targets",
    )
    parser.add_argument(
        '--variant', help='package one explicit board variant; defaults to its manifest default',
    )
    parser.add_argument(
        "--product",
        type=Path,
        help="schema 2 product manifest (default: products/companion/product.json)",
    )
    parser.add_argument("--build-dir", type=Path, help="ESP schema 2: explicit <out>/build from build_3_0.py")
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
    if args.build_dir and not args.board:
        parser.error("--build-dir requires --board")
    if args.variant and not args.board:
        parser.error('--variant requires --board')

    root = Path(__file__).resolve().parents[1]
    if args.product is not None:
        product_file = args.product if args.product.is_absolute() else (root / args.product)
        if not product_file.is_file():
            parser.exit(2, f"{parser.prog}: error: --product file not found: {args.product}\n")
    boards = load_boards(root)
    if args.board:
        target = find_board(boards, args.board)
        try:
            require_image_target(target)
        except PackageSelectionError as exc:
            parser.error(str(exc))
        selected = [target]
    else:
        selected = [board for board in boards if board.data["platform"] in IMAGE_PLATFORMS]
    try:
        if args.output:
            output = (root / args.output).resolve()
            artifacts = package_boards(root, [(board, output) for board in selected], args)
        else:
            artifacts = package_candidates(root, boards, selected, args)
    except PackageSelectionError as exc:
        parser.error(str(exc))
    except (ValueError, KeyError, TypeError, OSError) as exc:
        if any(map(generated_esp, selected)):
            parser.exit(1, f"{parser.prog}: invalid ESP validation build: {exc}\n")
        if not isinstance(exc, FileNotFoundError):
            raise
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
    from generate_3_0_config import utf8_output
    utf8_output()
    raise SystemExit(main())
