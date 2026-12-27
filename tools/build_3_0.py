#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Stage one isolated IDF 6.1 project from hardware + product; never flash."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from urllib.parse import urlsplit

import generate_3_0_config as gen
from firmware import product_build, tirtc_policy

IDF = gen.ROOT / "firmware/esp-idf"
# Chip profiles pin IDF dependencies, flash layout, memory and ABI settings.
PROFILES = gen.ESP_IDF_PROFILES

OTA_PANELS = {
    "lckfb-szpi-esp32s3": ("lckfb/szpi-esp32s3", "esp32s3", "s3", "legacy-dual-ota"),
    "waveshare-esp32p4-touch-lcd-43c-v10": ("waveshare/esp32p4-touch-lcd-43c", "esp32p4", "p4", "factory-dual-ota"),
}


def _ota_origin() -> str:
    """Match the device service's DNS-only HTTPS origin, without a path or credentials."""
    value = os.environ.get("XIAOTAI_OTA_DEVICE_ORIGIN", "")
    try:
        parsed = urlsplit(value)
        host, port = parsed.hostname or "", parsed.port
    except ValueError:
        host, port = "", None
    authority = host if port is None else f"{host}:{port}"
    label = r"[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?"
    # Discovery reads the original device service into XIAOTAI_ENDPOINT_URL_MAX bytes.
    if (not value.isascii() or len(value) >= 256 or not value.startswith("https://") or port == 0 or
            value[8:].lower() != authority or
            not all(re.fullmatch(label, part) for part in host.split("."))):
        raise gen.ConfigError("XIAOTAI_OTA_DEVICE_ORIGIN must be an HTTPS origin without a path")
    return value


def _ota_options(board_path: Path, board: dict, product: Path, out: Path | None,
                 release: bool, validation: list[str] | None) -> tuple[str, tuple[str, int]]:
    if validation and (release or os.environ.get("XIAOTAI_BUILD_PROFILE") == "release"):
        raise gen.ConfigError("--ota-validation cannot be used with --release")
    if not out or out.resolve().is_relative_to(gen.ROOT.resolve()):
        raise gen.ConfigError("--cloud-ota requires an isolated --out outside the repository")
    panel = OTA_PANELS.get(board["id"])
    if not panel or product.resolve() != (gen.ROOT / gen.COMPANION).resolve():
        raise gen.ConfigError("--cloud-ota requires an approved companion panel")
    path, target, wiring, layout = panel
    if (board_path.resolve() != (gen.ROOT / "boards" / path / "board.json").resolve()
            or board["target"] != target
            or board.get("wiring", {}).get(wiring, {}).get("partition_layout") != layout
            or not {"display", "touch"}.issubset(board["capabilities"])
            or any(board["peripherals"][name]["presence"] != "required" for name in ("display", "touch"))):
        raise gen.ConfigError("--cloud-ota requires the approved dual-slot layout and touch display")
    origin = _ota_origin()
    if validation:
        version, number = validation
        build = int(number) if re.fullmatch(r"[1-9][0-9]{0,9}", number) else 0
    else:
        version, build = gen.firmware_version(gen.ROOT)
    return origin, (version, build)


def _profile_dir(board_path: Path, board: dict) -> Path | None:
    """Use a native boot project only for its registered, unwired manifest."""
    target = board.get("target")
    if board.get("platform") != "esp-idf" or not isinstance(target, str) or target not in PROFILES:
        return None
    if board.get("wiring"):
        return IDF / PROFILES[target]
    # CLI SDK discovery also calls this before validation. Never take a path
    # from the input manifest, even if it claims an existing board ID.
    board_id = board.get("id")
    owner = gen.board_registry.LEGACY_BOARDS.get(board_id) if isinstance(board_id, str) else None
    if owner:
        version, manifest, project = owner
        native = gen.ROOT / project
        if (version == board.get("schema_version") == 2 and board.get("project_dir") == project
                and native.parent == IDF / target and board_path.resolve() == (gen.ROOT / manifest).resolve()):
            return native
    return None


def factory_updater_coprocessors(board: dict) -> list[tuple[str, dict]]:
    """Return sorted (key, entry) pairs for coprocessors provisioned via factory-updater."""
    coprocessors = board.get("coprocessors")
    if not isinstance(coprocessors, dict):
        return []
    return [
        (key, entry)
        for key, entry in sorted(coprocessors.items())
        if isinstance(entry, dict) and entry.get("firmware", {}).get("provisioning") == "factory-updater"
    ]


def check_factory_updater_policy(board: dict, updater_src: Path | None, *, release: bool) -> None:
    """Block release builds missing --factory-updater; warn prominently on dev builds."""
    required = factory_updater_coprocessors(board)
    if not required or updater_src is not None:
        return
    details = ", ".join(
        f"{key} ({co['target']}, {co['firmware']['stack']} {co['firmware'].get('protocol_version', 'n/a')})"
        for key, co in required
    )
    protos = ", ".join(
        co["firmware"]["protocol_version"]
        for _, co in required
        if "protocol_version" in co.get("firmware", {})
    ) or "目标协议版本"
    if release:
        raise gen.ConfigError(
            f"发布构建被拦截：板卡 {board['id']} 声明了 provisioning=factory-updater 的协处理器 "
            f"[{details}]，必须通过 --factory-updater 提供升级器镜像（或在板目录提供 factory/c6-updater.img）"
        )
    print(
        f"WARNING: 板卡 {board['id']} 声明了 provisioning=factory-updater 协处理器 [{details}]，"
        f"本次开发构建未提供 --factory-updater，已跳过 C6 离线升级器（0xd000 保持指向 ota_0）；"
        f"仅适用于协处理器已升级至对应协议版本 ({protos}) 的开发板。",
        file=sys.stderr,
        flush=True,
    )


def stage(board_path: Path, product: Path, out: Path | None, sdk: Path | None,
          factory_updater: Path | None = None, *, release: bool = False,
          cloud_ota: bool = False, ota_validation: list[str] | None = None):
    board, resolved = gen.validate(gen.ROOT, board_path, product)
    if ota_validation and not cloud_ota:
        raise gen.ConfigError("--ota-validation requires --cloud-ota")
    identity = None
    if cloud_ota:
        origin, identity = _ota_options(board_path, board, product, out, release, ota_validation)
    target = board["target"]
    if board["platform"] != "esp-idf" or target not in PROFILES:
        raise gen.ConfigError("no IDF profile for this platform/target")
    profile = _profile_dir(board_path, board)
    if profile is None:
        raise gen.ConfigError("new boards require wiring")
    sdk_version = board.get("sdk", {}).get("version") if isinstance(board.get("sdk"), dict) else None
    tirtc_entry = tirtc_policy.find_tirtc_component(gen.ROOT, target, sdk_version)
    if sdk:
        if not (profile / "sdkconfig.tirtc").is_file() or tirtc_entry is None:
            raise gen.ConfigError("missing or unsupported TiRTC package")
        ok, reason = tirtc_policy.validate_tirtc_dir(sdk, tirtc_entry)
        if not ok:
            raise gen.ConfigError(
                f"{reason}。请先执行：python3 tools/tirtc_sources.py fetch {tirtc_entry['id']}"
            )
    wiring = board.get("wiring")
    layout = (wiring or {}).get("p4", {}).get("partition_layout")
    updater_src = factory_updater
    if updater_src is None and layout == "factory-dual-ota":
        adjacent = board_path.with_name("factory") / "c6-updater.img"
        if adjacent.is_file():
            updater_src = adjacent
    if updater_src is not None and layout != "factory-dual-ota":
        raise gen.ConfigError("--factory-updater requires wiring.p4.partition_layout = factory-dual-ota")
    check_factory_updater_policy(board, updater_src, release=release)
    try:
        tirtc_policy.check_tirtc_policy(
            board,
            resolved,
            sdk,
            tirtc_entry,
            release=release,
            emit_warning=not bool(os.environ.get("_XIAOTAI_TIRTC_WARNED")),
        )
    except ValueError as exc:
        raise gen.ConfigError(str(exc)) from exc
    isolated = gen.standalone(board, board_path, product, gen.ROOT)
    if out and out.exists() and (not out.is_dir() or any(out.iterdir())):
        raise gen.ConfigError("--out must be a new or empty directory (avoid stale sdkconfig)")
    # Every check comes first, so a refusal leaves no directory and no file behind.
    files = gen.render(gen.ROOT, board_path, product, tirtc=bool(sdk), ota_identity=identity)
    if cloud_ota:
        # Keep the origin in the isolated project only, off the idf.py command line.
        files[gen.CMAKE_NAME] += (
            f"set(XIAOTAI_CLOUD_OTA ON)\nset(XIAOTAI_OTA_DEVICE_ORIGIN {gen.cmake_string(origin)})\n"
        ).encode("ascii")
    if isolated and not product_build.flash_size(board):
        raise gen.ConfigError("resources.flash_bytes: unsupported flash capacity, expected 4, 8, 16, 32, 64 or 128 MiB")
    if updater_src is not None:
        try:
            product_build.check_factory_updater(board, updater_src)
        except ValueError as exc:
            raise gen.ConfigError(str(exc)) from exc
    drift = gen.main_component_drift(gen.ROOT, board_path)
    if drift:
        raise gen.ConfigError("; ".join(drift))
    if not out:
        out = Path(tempfile.mkdtemp(prefix="xiaotai-"))
        print(f"Output: {out}", flush=True)
    project = out / "project"
    generated = project / "generated"
    generated.mkdir(parents=True)
    for name, data in files.items():
        (generated / name).write_bytes(data)
    shutil.copyfile(IDF / "app/CMakeLists.txt", project / "CMakeLists.txt")
    for name in ("partitions.csv", "dependencies.lock", "sdkconfig.defaults", "sdkconfig.tirtc"):
        if (profile / name).is_file():
            shutil.copyfile(profile / name, project / name)
    main = project / "main"
    main.mkdir()
    for name in ("Kconfig.projbuild", "idf_component.yml"):
        shutil.copyfile(profile / "main" / name, main / name)
    if wiring:
        template = gen.ROOT / "tools/firmware/project" if isolated else IDF / "app/main"
        if isolated:
            board = product_build.select(board, resolved)
            product_build.configure(project, board)
        else:
            if target == "esp32s3" and board["resources"].get("octal_memory") is False:
                defaults = project / "sdkconfig.defaults"
                text = product_build.psram_defaults(defaults.read_text(encoding="utf-8"), board["resources"])
                defaults.write_text(text, encoding="utf-8")
            product_build.write_declared_partitions(project, board)
        if updater_src is not None:
            product_build.stage_factory_updater(project, board, updater_src)
        for name in ("CMakeLists.txt", "main.c"):
            shutil.copyfile(template / name, main / name)
        if board["wiring"].get("hooks"):
            shutil.copyfile(board_path.with_name("board_hooks.c"), main / "board_hooks.c")
    else:
        for name in ("CMakeLists.txt", "main.c", "boot_contract.h", "boot_contract.c"):
            if (profile / "main" / name).is_file():
                shutil.copyfile(profile / "main" / name, main / name)
    return target, project


RECEIPT = "xiaotai_build_receipt.json"
STAGED_INPUTS = ("project/generated/xiaotai_product_config.h", "project/generated/xiaotai_3_0.cmake",
                 "project/generated/xiaotai_board_gen.c", "project/partitions.csv")
BUILT_INPUTS = ("project/sdkconfig", "build/project_description.json", "build/flasher_args.json",
                "build/partition_table/partition-table.bin", "build/xiaotai_app.bin", "build/xiaotai_app.elf")


def retire_receipt(out: Path) -> None:
    # An attempted rebuild may fail before staging (including nonempty --out).
    # Keep the old evidence, but never leave it at the live receipt path.
    build = out / "build"
    path = build / RECEIPT
    if build.resolve() != build or path.is_symlink():
        raise ValueError("refusing linked receipt location")
    if path.is_file():
        history = Path(tempfile.mkdtemp(prefix=".previous-receipt-", dir=build))
        path.replace(history / RECEIPT)


def validation_source(root: Path, board_path: Path, product_path: Path) -> dict:
    """Describe this checkout, not the IDF repository's git_revision."""
    def git(*args):
        return subprocess.check_output(["git", *args], cwd=root, stderr=subprocess.DEVNULL)

    root = root.resolve()
    board_file, product_file = (p.resolve().relative_to(root).as_posix() for p in (board_path, product_path))
    try:
        git("ls-files", "--error-unmatch", "--", "VERSION", board_file, product_file)
        commit = git("rev-parse", "--verify", "HEAD").decode("ascii").strip()
        if not re.fullmatch("[0-9a-f]{40}", commit):
            raise ValueError("validation requires a full source commit")
        dirty = bool(git("status", "--porcelain", "--untracked-files=normal"))
    except subprocess.CalledProcessError as exc:
        raise ValueError("validation requires tracked inputs and a Git commit") from exc
    board, product = gen.read_json(board_path), gen.read_json(product_path)
    variants = board["variants"]
    if (board.get("schema_version") != 2 or board.get("platform") != "esp-idf" or
            board.get("project_dir") != gen.board_registry.GENERIC_APP or
            board["target"] not in ("esp32s3", "esp32p4", "esp32c3", "esp32c6") or
            len(variants) != 1 or variants[0].get("default") is not True):
        raise ValueError("validation requires one unambiguous supported ESP schema 2 board variant")
    version, number = gen.firmware_version(root)
    return dict(schema_version=1, source_commit=commit, dirty=dirty, board_id=board["id"], product=product["id"],
                board_path=board_file, product_path=product_file, variant=variants[0]["name"], chip=board["target"],
                firmware_version=version, build_number=number)


def validation_hashes(out: Path, names) -> dict:
    hashes = {}
    for name in names:
        path = out / name
        if path.resolve(strict=True) != path or not path.is_file() or not path.stat().st_size:
            raise ValueError(f"expected a nonempty regular validation input: {name}")
        digest = hashlib.sha256()
        with path.open("rb") as handle:
            for chunk in iter(lambda: handle.read(1024 * 1024), b""):
                digest.update(chunk)
        hashes[name] = digest.hexdigest()
    return hashes


def write_receipt(args, out: Path, source: dict, staged: dict) -> None:
    build = out / "build"
    description = gen.read_json(build / "project_description.json")
    if (Path(description["project_path"]).resolve() != out / "project" or
            Path(description["build_dir"]).resolve() != build or
            description["target"] != source["chip"] or
            description["project_version"] != source["firmware_version"]):
        raise ValueError("unexpected validation build metadata")
    files = validation_hashes(out, STAGED_INPUTS + BUILT_INPUTS)
    after = validation_source(gen.ROOT, args.board, args.product)
    if after["source_commit"] != source["source_commit"]:
        raise ValueError("source HEAD changed during compilation; no build receipt")
    dirty = after["dirty"] or source["dirty"]
    if (any(files[key] != value for key, value in staged.items()) or
            after != dict(source, dirty=after["dirty"])):
        raise ValueError("validation inputs changed during compilation")
    receipt = dict(source, dirty=dirty, sdk_version=description["git_revision"], files=files)
    handle = tempfile.NamedTemporaryFile(dir=build, mode="w", encoding="utf-8", delete=False)
    try:
        with handle:
            json.dump(receipt, handle, sort_keys=True, indent=2)
            handle.write("\n")
        os.replace(handle.name, build / RECEIPT)
    finally:
        Path(handle.name).unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", type=Path, required=True)
    parser.add_argument("--product", type=Path, required=True)
    parser.add_argument("--out", type=Path, help="empty directory; default: a fresh temporary directory")
    parser.add_argument("--tirtc-dir", type=str, default=None,
                        help="path to official TiRTC SDK directory; pass empty string to disable auto-detection")
    parser.add_argument("--factory-updater", type=Path,
                        help="optional C6 factory updater image for factory-dual-ota boards")
    parser.add_argument("--release", action="store_true",
                        help="release build; require --factory-updater for factory-updater coprocessors")
    parser.add_argument("--cloud-ota", action="store_true",
                        help="enable OTA for approved panels; set XIAOTAI_OTA_DEVICE_ORIGIN and an external --out")
    parser.add_argument("--ota-validation", nargs=2, metavar=("VERSION", "BUILD"),
                        help="isolated non-release OTA validation only: 3.0.x and a positive build number")
    parser.add_argument("--generate-only", action="store_true")
    args = parser.parse_args()
    out = args.out.resolve() if args.out else None  # stage() makes the default one after every check.
    if out:
        try:
            retire_receipt(out)
        except (ValueError, OSError) as exc:
            parser.error(str(exc))
        print(f"Output: {out}", flush=True)
    if not args.generate_only:
        idf_script()  # Fail before creating an output directory.
    try:
        board_data = gen.read_json(args.board)
        profile_dir = _profile_dir(args.board, board_data) if isinstance(board_data, dict) else None
        sdk, tirtc_entry, tirtc_source = tirtc_policy.resolve_tirtc_dir(
            gen.ROOT,
            board_data if isinstance(board_data, dict) else {},
            cli_tirtc_dir=args.tirtc_dir,
            env=os.environ,
            profile_dir=profile_dir,
        )
    except (gen.ConfigError, ValueError, OSError) as exc:
        parser.error(str(exc))
    if sdk is not None:
        entry_id = tirtc_entry["id"] if tirtc_entry else "custom"
        print(f"TiRTC: {tirtc_source} ({entry_id}) -> {sdk}", flush=True)
    updater = args.factory_updater.resolve() if args.factory_updater else None
    release = args.release or os.environ.get("XIAOTAI_BUILD_PROFILE") == "release"
    try:
        source = None
        # Source archives, external projects and isolated OTA overrides still
        # build normally, but cannot supply repository validation provenance.
        if (not args.generate_only and not args.ota_validation and isinstance(board_data, dict)
                and (gen.ROOT / ".git").exists()
                and board_data.get("target") in ("esp32s3", "esp32p4", "esp32c3", "esp32c6")
                and args.board.resolve().is_relative_to(gen.ROOT)
                and args.product.resolve().is_relative_to(gen.ROOT)):
            source = validation_source(gen.ROOT, args.board, args.product)
        target, project = stage(args.board, args.product, out, sdk, factory_updater=updater, release=release,
                                cloud_ota=args.cloud_ota, ota_validation=args.ota_validation)
        if args.generate_only:
            return 0
        staged = validation_hashes(project.parent, STAGED_INPUTS) if source else None
        result = compile_project(target, project, project.parent, sdk)
        if not result and source:
            write_receipt(args, project.parent, source, staged)
        return result
    except (KeyError, TypeError, ValueError, OSError) as exc:
        parser.error(str(exc))


def idf_script() -> Path:
    # Never resolve a missing or relative SDK against an external project's cwd.
    root = os.environ.get("IDF_PATH")
    if not root or not Path(root).is_absolute():
        raise SystemExit("IDF_PATH must be an absolute path to an activated ESP-IDF 6.1 installation")
    idf = Path(root) / "tools/idf.py"
    if not idf.is_file():
        raise SystemExit("IDF_PATH does not contain tools/idf.py")
    return idf


def compile_project(target, project, out, sdk):
    idf = idf_script()
    env = os.environ.copy()
    env.pop("XIAOTAI_TIRTC_DIR", None)
    env.pop("XIAOTAI_OTA_DEVICE_ORIGIN", None)
    return subprocess.call([sys.executable, str(idf), "--preview", "-C", str(project), "-B", str(out / "build"),
                            f"-DIDF_TARGET={target}", f"-DXIAOTAI_ROOT={gen.ROOT.as_posix()}",
                            f"-DXIAOTAI_TIRTC_DIR={sdk.as_posix() if sdk else ''}", "build"], env=env)


if __name__ == "__main__":
    gen.utf8_output()
    sys.exit(main())
