#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Stage one isolated IDF 6.1 project from hardware + product; never flash."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import sys
import tempfile
from urllib.parse import urlsplit

import generate_3_0_config as gen
from firmware import app_only_flash, product_build, tirtc_policy
from firmware.platforms import esp_idf_project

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


def _cmake_components(cmake_bytes: bytes) -> set[str]:
    match = re.search(r"set\(XIAOTAI_COMPONENTS\b([^)]*)\)", cmake_bytes.decode("ascii"))
    return set(match.group(1).split()) if match else set()


def _quad_state(template: Path, board: dict, product: dict, components: set[str] | None = None) -> str:
    fragment = (template / "quad_state.lf").read_text(encoding="utf-8")
    features = set(product["features"])
    if "ai_talk" in features:
        fragment += (
            "    live_session_ai:s_ai_wire_msg (quad_state)\n"
            "    live_session_ai:s_ai_scratch (quad_state)\n"
            "    live_session_ai:s_ai_turn (quad_state)\n"
        )
    if components is not None and "xiaotai_status_panel" in components:
        fragment += (
            "\n[mapping:quad_status_panel_state]\narchive: libxiaotai_status_panel.a\n"
            "entries:\n    live_screen:s_ui_app_screen (quad_state)\n"
        )
    # The live IDF project links companion_ui only on the LVGL route.
    if gen.ui_stack(board, product, isolated=False) != "lvgl":
        return fragment
    fragment += ("\n[mapping:quad_ui_state]\narchive: libxiaotai_companion_ui.a\n"
                 "entries:\n    companion_ui:s_state (quad_state)\n")
    if "room" in features:
        fragment += "    companion_ui:s_member_stage (quad_state)\n"
    # COMPANION_PHONE in companion_modes.h.
    if features & {"call", "video_call", "wechat"}:
        fragment += (
            "    companion_contacts:s_recent_stage (quad_state)\n"
            "    companion_contacts:s_contacts_stage (quad_state)\n"
        )
    return fragment


def stage(board_path: Path, product: Path, out: Path | None, sdk: Path | None,
          factory_updater: Path | None = None, *, release: bool = False,
          cloud_ota: bool = False, ota_validation: list[str] | None = None, s31_single_slot: bool = False,
          kws_xiaozhi: str | None = None, kws_phrase: str | None = None):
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
    # A registered board can opt into the same factory layout as the CLI.
    single_profile = board_path.with_name("sdkconfig.single-slot.defaults")
    board_slot = target == "esp32s31" and not isolated and single_profile.is_file()
    s31_single_slot = s31_single_slot or board_slot
    if s31_single_slot:
        gen.check_s31_single_slot(board, isolated)
    if out and out.exists() and (not out.is_dir() or any(out.iterdir())):
        raise gen.ConfigError("--out must be a new or empty directory (avoid stale sdkconfig)")
    # Every check comes first, so a refusal leaves no directory and no file behind.
    files = gen.render(gen.ROOT, board_path, product, tirtc=bool(sdk), ota_identity=identity)
    if cloud_ota:
        # Keep the origin in the isolated project only, off the idf.py command line.
        files[gen.CMAKE_NAME] += (
            f"set(XIAOTAI_CLOUD_OTA ON)\nset(XIAOTAI_OTA_DEVICE_ORIGIN {gen.cmake_string(origin)})\n"
        ).encode("ascii")
    if (isolated or s31_single_slot) and not product_build.flash_size(board):
        raise gen.ConfigError("resources.flash_bytes: unsupported flash capacity, expected 4, 8, 16, 32, 64 or 128 MiB")
    if updater_src is not None:
        try:
            product_build.check_factory_updater(board, updater_src)
        except ValueError as exc:
            raise gen.ConfigError(str(exc)) from exc
    drift = gen.main_component_drift(gen.ROOT, board_path)
    if drift:
        raise gen.ConfigError("; ".join(drift))
    implicit = out is None
    if implicit:
        out = Path(tempfile.mkdtemp(prefix="xiaotai-")).resolve()
        print(f"Output: {out}", flush=True)
    if kws_xiaozhi:
        try:
            files[gen.CMAKE_NAME] += esp_idf_project.stage_wake(out, resolved, kws_xiaozhi, kws_phrase)
        except (ValueError, OSError):
            if implicit:
                shutil.rmtree(out)
            raise
    project = out / "project"
    generated = project / "generated"
    generated.mkdir(parents=True, exist_ok=True)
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
            if s31_single_slot:
                if board_slot:
                    shutil.copyfile(single_profile, project / "sdkconfig.defaults")
                    # Do not inherit CDC, CO5300 or the AEC stack from the chip profile.
                    shutil.copyfile(board_path.with_name("idf_component.yml"), main / "idf_component.yml")
                    (project / "dependencies.lock").unlink(missing_ok=True)
                product_build.configure_memory(project, board)
            elif target == "esp32s3":
                defaults = project / "sdkconfig.defaults"
                text = product_build.psram_defaults(defaults.read_text(encoding="utf-8"), board["resources"])
                defaults.write_text(text, encoding="utf-8")
                if board["resources"]["psram_bytes"]:
                    components = _cmake_components(files[gen.CMAKE_NAME])
                    (main / "quad_state.lf").write_text(
                        _quad_state(template, board, resolved, components=components), encoding="utf-8"
                    )
            product_build.write_declared_partitions(project, board, s31_single_slot=s31_single_slot)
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
RECEIPT_TARGETS = ("esp32s3", "esp32p4", "esp32c3", "esp32c6")  # S31 retains its factory system.
STAGED_INPUTS = ("project/generated/xiaotai_product_config.h", "project/generated/xiaotai_3_0.cmake",
                 "project/generated/xiaotai_board_gen.c", "project/partitions.csv")
BUILD_METADATA = ("project/sdkconfig", "build/project_description.json", "build/flasher_args.json", "build/flash_args")
STAGED_UPDATER = "project/factory/c6-updater.img"


def retire_receipt(out: Path) -> None:
    # An attempted rebuild may fail before staging (including nonempty --out).
    # Keep the old evidence, but never leave it at the live receipt path.
    build = out / "build"
    path = build / RECEIPT
    if build.resolve() != build or path.is_symlink():
        raise ValueError("refusing linked receipt location")
    if path.is_file():
        history = Path(tempfile.mkdtemp(prefix=".previous-receipt-", dir=out.parent))
        path.replace(history / RECEIPT)
        if not any(build.iterdir()):
            build.rmdir()  # Only a stale receipt was present. Never remove other build outputs.


class ProvenanceUnavailable(ValueError):
    """Only an ordinary development build may proceed without Git evidence."""


def _staged_paths(out: Path) -> set[str]:
    """Capture the generated product's actual source set before invoking IDF."""
    names = set(STAGED_INPUTS)
    for folder in ("project/generated", "project/main"):
        if (out / folder).is_dir():
            names.update(p.relative_to(out).as_posix() for p in (out / folder).iterdir() if p.is_file())
    for name in ("project/CMakeLists.txt", "project/sdkconfig.defaults", "project/sdkconfig.tirtc", STAGED_UPDATER):
        if (out / name).exists():
            names.add(name)
    return names


def _generated_file(name: str, staged) -> bool:
    """Exclude the stage snapshot and IDF outputs, not arbitrary new project files."""
    if name in staged or name in ("project/sdkconfig", "project/sdkconfig.old", "project/dependencies.lock"):
        return True
    if name.startswith("project/managed_components/"):
        return True
    path = PurePosixPath(name)
    if len(path.parts) < 2 or path.parts[0] != "build":
        return False
    if name == "build/setup.html.S" or path.name == "cmake_install.cmake":
        return True
    return (path.suffix.lower() not in {".c", ".h", ".cpp", ".hpp", ".s", ".py", ".cc", ".rs", ".lua", ".cmake"}
            or "CMakeFiles" in path.parts or path.parts[1] in {"config", "esp-idf", "bootloader", "bootloader-prefix",
                                                               "toolchain", "xiaotai_components"})


def _source_dirty(git, root, fresh_out, staged):
    if not fresh_out or not fresh_out.is_relative_to(root) or fresh_out == root:
        return bool(git("status", "--porcelain", "--untracked-files=normal"))
    prefix = fresh_out.relative_to(root).as_posix() + "/"
    if git("--literal-pathspecs", "ls-files", "--", prefix):
        return True
    for record in git("status", "--porcelain=v1", "-z", "--untracked-files=all").split(b"\0"):
        if not record:
            continue
        path = os.fsdecode(record[3:])
        if not record.startswith(b"?? ") or not path.startswith(prefix) or not _generated_file(path[len(prefix):], staged):
            return True
    return False


def validation_source(root: Path, board_path: Path, product_path: Path, *, fresh_out=None, staged=()) -> dict:
    """Describe this checkout, not the IDF repository's git_revision."""
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("GIT_")}

    def git(*args):
        return subprocess.check_output(["git", *args], cwd=root, env=env, stderr=subprocess.PIPE)

    root = root.resolve()
    if not (root / ".git").exists():
        raise ProvenanceUnavailable("no Git checkout")
    board_file, product_file = (p.resolve().relative_to(root).as_posix() for p in (board_path, product_path))
    try:
        top = git("rev-parse", "--show-toplevel").decode("utf-8").rstrip("\r\n")
        if Path(top).resolve() != root:
            raise ProvenanceUnavailable("Git worktree does not match the application root")
        git("--literal-pathspecs", "ls-files", "--error-unmatch", "--", "VERSION", board_file, product_file)
        commit = git("rev-parse", "--verify", "HEAD").decode("ascii").strip()
        if not re.fullmatch("[0-9a-f]{40}", commit):
            raise ProvenanceUnavailable("validation requires a full source commit")
        dirty = _source_dirty(git, root, fresh_out, staged)
    except subprocess.CalledProcessError as exc:
        # Surface Git's reason, not its additional commands or local paths.
        message = (exc.stderr or b"").decode("utf-8", "replace").splitlines()
        reason = message[0].split("'")[0].strip() if message else "unreadable repository"
        if exc.returncode == 1:
            reason = "untracked build input"
        raise ProvenanceUnavailable(f"Git exit {exc.returncode}: {reason}") from exc
    except (OSError, UnicodeError) as exc:
        raise ProvenanceUnavailable("cannot read Git source identity") from exc
    board, product = gen.read_json(board_path), gen.read_json(product_path)
    variants = board.get("variants") if isinstance(board, dict) else None
    if (not isinstance(variants, list) or len(variants) != 1 or not isinstance(variants[0], dict)
            or not isinstance(product, dict) or not all(isinstance(field, str) and field.strip()
                for field in (board.get("id"), product.get("id"), variants[0].get("name")))):
        raise ValueError("invalid board, product or variant identity")
    if (board.get("schema_version") != 2 or board.get("platform") != "esp-idf" or
            board.get("project_dir") != gen.board_registry.GENERIC_APP or
            board["target"] not in RECEIPT_TARGETS or
            variants[0].get("default") is not True):
        raise ValueError("validation requires one unambiguous supported ESP schema 2 board variant")
    version, number = gen.firmware_version(root)
    return dict(schema_version=1, source_commit=commit, dirty=dirty, board_id=board["id"], product=product["id"],
                board_path=board_file, product_path=product_file, variant=variants[0]["name"], chip=board["target"],
                firmware_version=version, build_number=number)


def build_source(args, board, release):
    if (args.generate_only or not isinstance(board, dict) or
            board.get("target") not in RECEIPT_TARGETS):
        return None
    try:
        if (not args.board.resolve().is_relative_to((gen.ROOT / "boards").resolve()) or
                not args.product.resolve().is_relative_to((gen.ROOT / "products").resolve())):
            raise ProvenanceUnavailable("external board or product manifest")
        return validation_source(gen.ROOT, args.board, args.product)
    except ProvenanceUnavailable as exc:
        if release or args.ota_validation:
            raise
        print(f"WARNING: {exc}; development build only, no build receipt", file=sys.stderr)
        return None


def _artifact(out, name):
    if (not isinstance(name, str) or not name or "\\" in name or ":" in name
            or name.startswith("/") or any(part in ("", ".", "..") for part in name.split("/"))):
        raise ValueError(f"invalid validation artifact path: {name}")
    path = out / name
    if path.resolve(strict=True) != path or not path.is_file() or not path.stat().st_size:
        raise ValueError(f"expected a nonempty regular validation input: {name}")
    return path


def validation_hashes(out: Path, names) -> dict:
    hashes = {}
    for name in names:
        path = _artifact(out, name)
        digest = hashlib.sha256()
        with path.open("rb") as handle:
            for chunk in iter(lambda: handle.read(1024 * 1024), b""):
                digest.update(chunk)
        hashes[name] = digest.hexdigest()
    return hashes


def validation_metadata(path: Path) -> dict:
    def unique(pairs):
        obj = {}
        for key, value in pairs:
            if key in obj:
                raise ValueError(f"{path.name}: duplicate field {key}")
            obj[key] = value
        return obj

    result = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique)
    if not isinstance(result, dict):
        raise ValueError(f"{path.name}: expected a JSON object")
    return result


def _offset(value):
    if isinstance(value, str) and re.fullmatch(r"0[xX][0-9A-Fa-f]+|[0-9]+", value):
        return int(value, 16 if value.lower().startswith("0x") else 10)
    if type(value) is int and value >= 0:
        return value
    raise ValueError("invalid flash offset")


def _flash_map(pairs):
    files = {}
    for address, name in pairs:
        offset = _offset(address)
        if not isinstance(name, str) or not name.strip() or offset in files or name in files.values():
            raise ValueError("invalid or duplicate flash mapping")
        files[offset] = name
    return files


def _flash_args(path):
    lines = [line.split() for line in path.read_text(encoding="utf-8").splitlines() if line.strip()]
    if lines and lines[0][0].startswith("--"):
        flags = lines.pop(0)
        if (len(flags) % 2 or set(flags[::2]) - {"--flash-mode", "--flash-size", "--flash-freq"}
                or any(not value.isalnum() for value in flags[1::2])):
            raise ValueError("unexpected flash_args options")
    return _flash_map(lines)


def _expected_roles(out, target, updater):
    rows = app_only_flash.read_csv(_artifact(out, "project/partitions.csv"))
    slots = {name: offset for name, _, _, offset, _ in rows}
    labels = {"factory": (0, 0), "otadata": (1, 0), "ota_0": (0, 16)}
    if (len(slots) != len(rows) or ("otadata" in slots) != ("ota_0" in slots)
            or any(name in labels and (kind, subtype) != labels[name] for name, kind, subtype, _, _ in rows)):
        raise ValueError("ambiguous partition layout")
    roles = {
        "bootloader": (0x2000 if target == "esp32p4" else 0, "bootloader/bootloader.bin"),
        "partition-table": (0x8000, "partition_table/partition-table.bin"),
        "app": (slots["ota_0" if "ota_0" in slots else "factory"], "xiaotai_app.bin"),
    }
    # Mirror flash_factory.cmake: leave factory untouched and boot ota_0
    # directly when the P4 companion updater was not supplied.
    factory_ota = "factory" in slots and "ota_0" in slots
    if factory_ota and (target != "esp32p4" or (slots["factory"], slots["otadata"], slots["ota_0"])
                        != (0x10000, 0xd000, 0x200000)):
        raise ValueError("invalid factory-dual-ota slots")
    if updater:
        if not factory_ota:
            raise ValueError("factory updater outside factory-dual-ota layout")
        roles["factory"] = (slots["factory"], "c6-updater.img")
    if "otadata" in slots:
        image = "ota_data_ota0_initial.bin" if factory_ota and not updater else "ota_data_initial.bin"
        roles["otadata"] = (slots["otadata"], image)
    return roles


def validation_artifacts(out: Path, target: str):
    desc = validation_metadata(_artifact(out, "build/project_description.json"))
    flasher = validation_metadata(_artifact(out, "build/flasher_args.json"))
    if (desc["app_bin"] != "xiaotai_app.bin" or desc["app_elf"] != "xiaotai_app.elf"
            or desc["app_bin"] != flasher["app"]["file"] or flasher["extra_esptool_args"]["chip"] != target):
        raise ValueError("application files or chip differ from the generated project")
    sdk = desc["git_revision"]
    if not isinstance(sdk, str) or not re.fullmatch(r"v?[0-9]+\.[0-9]+\.[0-9]+", sdk):
        raise ValueError("invalid SDK version")
    staged = _staged_paths(out)
    roles = _expected_roles(out, target, STAGED_UPDATER in staged)
    declared = {key for key, value in flasher.items()
                if isinstance(value, dict) and ("file" in value or "offset" in value)}
    if (not isinstance(flasher["flash_files"], dict) or declared != roles.keys()
            or ({"factory", "otadata"} & flasher.keys()) - roles.keys()):
        raise ValueError("unexpected flash role")
    files = _flash_map(flasher["flash_files"].items())
    for role, expected in roles.items():
        entry = flasher.get(role)
        if not isinstance(entry, dict) or (_offset(entry.get("offset")), entry.get("file")) != expected:
            raise ValueError(f"mismatched flash entry: {role}")
    if files != _flash_map(roles.values()) or files != _flash_args(_artifact(out, "build/flash_args")):
        raise ValueError("flash_files, flash_args and partition roles must agree")
    names = {f"build/{name}" for name in (*files.values(), desc["app_elf"])}
    hashes = validation_hashes(out, staged.union(BUILD_METADATA, names))
    if STAGED_UPDATER in staged and hashes[STAGED_UPDATER] != hashes["build/c6-updater.img"]:
        raise ValueError("factory updater differs from staged image")
    return desc, flasher, hashes


def write_receipt(args, out: Path, source: dict, staged: dict, *, fresh_out=None) -> None:
    build = out / "build"
    description, _, files = validation_artifacts(out, source["chip"])
    override = getattr(args, "ota_validation", None)
    version = override[0] if override else source["firmware_version"]
    if (Path(description["project_path"]).resolve() != out / "project" or
            Path(description["build_dir"]).resolve() != build or
            description["target"] != source["chip"] or
            description["project_version"] != version):
        raise ValueError("unexpected validation build metadata")
    # Git unavailable at startup permits development without a receipt. Once
    # provenance was captured, losing it mid-build must fail just like HEAD drift.
    after = validation_source(gen.ROOT, args.board, args.product, fresh_out=fresh_out, staged=staged)
    if after["source_commit"] != source["source_commit"]:
        raise ValueError("source HEAD changed during compilation; no build receipt")
    dirty = after["dirty"] or source["dirty"]
    if (any(files[key] != value for key, value in staged.items()) or
            (STAGED_UPDATER in files) != (STAGED_UPDATER in staged) or
            after != dict(source, dirty=after["dirty"])):
        raise ValueError("validation inputs changed during compilation")
    receipt = dict(source, dirty=dirty, sdk_version=description["git_revision"], files=files)
    if fresh_out and fresh_out.is_relative_to(gen.ROOT):
        receipt["isolated_output"] = True
    if override:
        receipt.update(ota_validation=True, firmware_version=version, build_number=int(override[1]))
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
    parser.add_argument("--s31-single-slot", action="store_true",
                        help="Use factory at 0x10000 for a registered ESP32-S31 without launcher_wifi")
    esp_idf_project.add_wake_options(parser)
    args = parser.parse_args()
    esp_idf_project.wake_options(parser, args)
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
        source = build_source(args, board_data, release)
        fresh = not out or not out.exists() or (out.is_dir() and not any(out.iterdir()))
        target, project = stage(args.board, args.product, out, sdk, factory_updater=updater, release=release,
                                cloud_ota=args.cloud_ota, ota_validation=args.ota_validation,
                                s31_single_slot=args.s31_single_slot, kws_xiaozhi=args.kws_xiaozhi,
                                kws_phrase=args.kws_phrase)
        if args.generate_only:
            return 0
        staged = validation_hashes(project.parent, _staged_paths(project.parent)) if source else None
        result = compile_project(target, project, project.parent, sdk)
        if not result and source:
            write_receipt(args, project.parent, source, staged, fresh_out=project.parent if fresh else None)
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
