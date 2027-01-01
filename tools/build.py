#!/usr/bin/env python3
"""Unified XiaoTai board build dispatcher."""

from __future__ import annotations

import argparse
from contextlib import nullcontext
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys

from firmware import board_registry, board_wiring, tirtc_policy
from firmware.board_registry import ManifestError, build_command, find_board, load_boards
from firmware.firmware_version import read_board_version, reserve_esp_build
from firmware.platforms import esp_idf_project


def build_environment(release: bool,
                      base: dict[str, str] | None = None) -> dict[str, str]:
    """Return a clean build environment with an explicit profile."""
    environment = dict(os.environ if base is None else base)
    environment.pop("XIAOTAI_BUILD_PROFILE", None)
    if release:
        environment["XIAOTAI_BUILD_PROFILE"] = "release"
    return environment


def prepare_dependency_lock(project_dir: Path) -> bool:
    """Expand portable project-local paths before ESP-IDF configures.

    The component manager resolves relative local sources from its CMake build
    directory, not from the project directory.  Give it an unambiguous path
    for the build, then normalize the lock again after the command finishes.
    """
    lock = project_dir / "dependencies.lock"
    if not lock.is_file():
        return False
    contents = lock.read_text(encoding="utf-8")
    prepared = contents.replace("path: $PWD/", f"path: {project_dir.resolve().as_posix()}/")
    if prepared == contents:
        return False
    with lock.open("w", encoding="utf-8", newline="\n") as stream:
        stream.write(prepared)
    return True


def _normalize_lock_line(line: str, prefixes: tuple[str, ...]) -> str:
    marker = "path: "
    index = line.find(marker)
    if index < 0:
        return line
    value = line[index + len(marker):]
    for prefix in prefixes:
        if value.startswith(prefix):
            rest = value[len(prefix):]
            if "\\" in prefix:
                rest = rest.replace("\\", "/")
            return f"{line[:index]}{marker}$PWD/{rest}"
    return line


def normalize_dependency_lock(project_dir: Path) -> bool:
    """Remove checkout-specific project prefixes written by ESP-IDF.

    The component manager resolves ``$PWD`` local component sources while it
    configures a project and writes the absolute result back to
    ``dependencies.lock``.  Keeping that generated prefix would make a clean
    build dirty on every checkout and would break another developer's clone.
    """
    lock = project_dir / "dependencies.lock"
    if not lock.is_file():
        return False
    contents = lock.read_text(encoding="utf-8")
    resolved = project_dir.resolve()
    candidates = [f"{resolved.as_posix()}/", f"{resolved}/"]
    if str(resolved) != resolved.as_posix():
        candidates.append(f"{resolved}\\")
    prefixes = tuple(dict.fromkeys(candidates))
    normalized = "".join(_normalize_lock_line(line, prefixes) for line in contents.splitlines(keepends=True))
    if normalized == contents:
        return False
    with lock.open("w", encoding="utf-8", newline="\n") as stream:
        stream.write(normalized)
    return True


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__,
                                     epilog="External 3.0 projects: init / validate / build / sim DIR --help")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--list-boards", action="store_true", help="list registered boards")
    action.add_argument("--validate", action="store_true", help="validate manifests")
    action.add_argument("--board", metavar="ID", help="build one registered board")
    action.add_argument("--all", action="store_true", help="build every registered board")
    parser.add_argument("--product", type=Path, help="schema 2 shared-app product ID or products/<id>/product.json")
    parser.add_argument("--out", type=Path, help="output directory for ESP-IDF shared apps or a new Byle diagnostic link")
    parser.add_argument(
        "--factory-updater",
        type=Path,
        help="optional C6 factory updater image for factory-dual-ota ESP-IDF shared-app builds",
    )
    parser.add_argument(
        "--tirtc-dir",
        type=str,
        default=None,
        help="optional official TiRTC SDK directory for schema 2 ESP-IDF builds; pass empty string to disable auto-detection",
    )
    parser.add_argument("--variant", help="build variant; defaults to the manifest default")
    parser.add_argument("--dry-run", action="store_true", help="print the selected command only")
    parser.add_argument(
        "--release",
        action="store_true",
        help="build an online release candidate; use the default profile for local debugging",
    )
    parser.add_argument(
        "--keep-going",
        action="store_true",
        help="with --all, continue after a board build fails",
    )
    action.add_argument("--validate-only", nargs="?", const=True, type=Path, metavar="MANIFEST",
                        help="check board contracts without compiling (requires jsonschema)")
    parser.add_argument("--json", action="store_true", help="return validation errors as JSON")
    parser.add_argument("--format", choices=["json"], help="alias for --json")
    esp_idf_project.add_wake_options(parser)
    args = parser.parse_args()
    args.wake = esp_idf_project.wake_options(parser, args)
    if args.product is not None:
        if not args.board:
            parser.error("--product requires --board")
        if board_registry.ID_PATTERN.fullmatch(str(args.product)):
            args.product = Path("products") / args.product / "product.json"
    if (args.out is not None or args.factory_updater is not None or args.tirtc_dir is not None) and not args.board:
        parser.error("--out, --factory-updater and --tirtc-dir require --board")
    if (args.json or args.format) and not (args.validate or args.validate_only):
        parser.error("JSON output requires --validate or --validate-only")
    if args.validate and (args.json or args.format):
        args.validate_only = True
    return args


def print_build(
    root: Path,
    board,
    variant: str,
    product: Path | None = None,
    *,
    out: Path | None = None,
    factory_updater: Path | None = None,
    tirtc_dir: Path | str | None = None,
    release: bool = False,
    wake: list[str] | None = None,
) -> tuple[list[str], Path]:
    kwargs: dict[str, object] = {}
    if out is not None:
        kwargs["out"] = out
    if factory_updater is not None:
        kwargs["factory_updater"] = factory_updater
    if tirtc_dir is not None:
        kwargs["tirtc_dir"] = tirtc_dir
    if release:
        kwargs["release"] = True
    command, cwd = build_command(root, board, variant, product, **kwargs)
    if wake:
        command.extend(wake)
    variant_data = next(item for item in board.data["variants"] if item["name"] == variant)
    print(f"board: {board.id}")
    print(f"variant: {variant}")
    # Schema 2 boards leave interaction and layout to product.json.
    print(f"interaction: {variant_data.get('interaction_profile', 'product.json')}")
    print(f"layout: {variant_data.get('layout_profile', 'product.json')}")
    print(f"project: {cwd.relative_to(root)}")
    if tirtc_dir is not None:
        print(f"tirtc: {'disabled' if str(tirtc_dir) == '' else Path(tirtc_dir).resolve()}")
    print(f"command: {shlex.join(command)}")
    return command, cwd


def reject_number(value):
    raise ValueError(f"Expected integer JSON numbers, got {value}")


def pointer_token(key) -> str:
    return str(key).replace("~", "~0").replace("/", "~1")


def contract_errors(root: Path, manifest: Path | None) -> list[dict[str, str]]:
    """Return JSON Pointer diagnostics without requiring a build project for a draft."""
    from jsonschema import Draft202012Validator

    directory = root / "boards/schema"
    validator = Draft202012Validator(json.loads((directory / "board.schema.json").read_text(encoding="utf-8")))
    chips = json.loads((directory / "chips.json").read_text(encoding="utf-8"))["chips"]
    devices = json.loads((directory / "devices.json").read_text(encoding="utf-8"))["devices"]
    paths = [manifest] if manifest else sorted((root / "boards").glob("*/*/board.json"))
    errors = []
    for path in paths:
        file = (path.name or "board.json") if manifest else path.relative_to(root).as_posix()
        before = len(errors)

        def report(code, pointer, message, hint):
            errors.append(dict(file=file, code=code, path=pointer, message=message, hint=hint))

        try:
            data = json.loads(path.read_text(encoding="utf-8"), parse_float=reject_number, parse_constant=reject_number)
        except (OSError, ValueError) as exc:
            report("INVALID_JSON", "", getattr(exc, "strerror", None) or str(exc), "Supply a readable UTF-8 JSON file.")
            continue
        if isinstance(data, dict) and data.get("platform") == "linux" and isinstance(data.get("project_dir"), str):
            # Use the same lexical path as the registry for the schema constant.
            data["project_dir"] = Path(data["project_dir"].replace("\\", "/")).as_posix()
        for issue in validator.iter_errors(data):
            pointer = "".join("/" + pointer_token(k) for k in issue.absolute_path)
            if issue.validator == "required":
                for key in issue.validator_value:
                    if key not in issue.instance:
                        report("REQUIRED", pointer + "/" + key, f"Missing {key}.", f"Add {key} to this object.")
            elif issue.validator in ("additionalProperties", "unevaluatedProperties"):
                known = set(issue.schema.get("properties", {}))
                if issue.validator == "unevaluatedProperties":
                    known.update(validator.schema["$defs"]["device"]["properties"])
                for key in sorted(issue.instance.keys() - known):
                    token = pointer_token(key)
                    report("UNKNOWN_FIELD", pointer + "/" + token, f"Unknown field {key}.",
                           "Remove it or use one of " + ", ".join(sorted(known)) + ".")
            else:
                report("SCHEMA", pointer, issue.message, f"Use {issue.validator} = {issue.validator_value}.")
        if not isinstance(data, dict):
            continue
        resources = data.get("resources")
        if isinstance(resources, dict) and isinstance(resources.get("reserved_bytes"), dict):
            for key, used in resources["reserved_bytes"].items():
                if key not in ("flash_bytes", "psram_bytes", "ram_bytes"):
                    continue
                capacity = resources.get(key)
                if type(used) is int and used > 0 and (capacity is None or type(capacity) is int and used > capacity):
                    report("OVER_BUDGET", "/resources/reserved_bytes/" + key,
                           f"Reserved {used} bytes, capacity {capacity if capacity is not None else 'unknown'}.",
                           f"Confirm resources/{key} and reduce reservations to fit.")
        target = data.get("target")
        if isinstance(target, str) and target in chips and isinstance(data.get("wiring"), dict):
            check_wiring(data, chips[target], devices, report)
        if len(errors) == before:
            try:
                data = board_registry.validate_board_facts(root, path, data)
                if data["schema_version"] == 2 and ("wiring" in data or data["platform"] == "beken"):
                    board_wiring.validate_drivers(data)
            except (ManifestError, board_wiring.WiringError) as exc:
                report("HARDWARE", exc.path,
                       str(exc), "Align capabilities, parts and buses with the selected drivers.")
    if not manifest and not errors:
        try:
            load_boards(root)
        except ManifestError as exc:
            errors.append(dict(file="boards", code="REGISTRY", path="", message=str(exc),
                               hint="Check project paths, board IDs and adjacent files."))
    return list({(e["file"], e["code"], e["path"], e["message"]): e for e in errors}.values())


def check_wiring(data, chip, devices, report):
    allowed = chip.get("documented_straps", {}).get(str(data.get("id")), {})
    owners = {}
    reserved = chip["flash"] + chip["psram"]
    resources = data.get("resources")
    if not isinstance(resources, dict) or resources.get("octal_memory") is not False:
        reserved += chip["octal_memory"]

    def claim(pin, path):
        if type(pin) is not int or pin == -1:
            return
        hint = "Choose an unused non-strapping GPIO outside the memory bus in chips.json."
        if pin in owners:
            report("PIN_CONFLICT", path, f"GPIO {pin} is also used by {owners[pin]}.", hint)
            return
        owners[pin] = path
        if pin not in chip["gpio"]:
            report("INVALID_PIN", path, f"GPIO {pin} does not exist on this target.", hint)
        elif pin in reserved:
            report("RESERVED_PIN", path, f"GPIO {pin} is reserved for flash or PSRAM.", hint)
        elif pin in chip["strapping"] and allowed.get(path) != pin and not (
                path == "/wiring/devices/buttons/0/pin" and allowed.get("/wiring/devices/buttons/pin") == pin):
            report("STRAPPING_PIN", path, f"GPIO {pin} controls boot configuration.", hint)

    def claim_pins(prefix, spec):
        for field, value in spec.items():
            path = prefix + "/" + pointer_token(field)
            if field == "pin" or field.endswith("_pin"):
                claim(value, path)
            elif field == "data_pins" and isinstance(value, list):
                for index, pin in enumerate(value):
                    claim(pin, f"{path}/{index}")
            elif isinstance(value, dict):
                # buses.i2s may split into rx and tx, one level deeper.
                claim_pins(path, value)

    def check_entry(group, prefix, spec):
        if not isinstance(spec, dict):
            return
        driver = spec.get("driver")
        if group == "devices" and isinstance(driver, str) and driver in devices:
            targets = devices[driver]["targets"]
            if data["target"] not in targets:
                report("DRIVER_TARGET", prefix + "/driver", f"{driver} requires one of {targets}.",
                       "Select a driver supporting this target in devices.json.")
        claim_pins(prefix, spec)

    for group in ("buses", "devices"):
        entries = data["wiring"].get(group)
        if not isinstance(entries, dict):
            continue
        for name, spec in entries.items():
            prefix = f"/wiring/{group}/{pointer_token(name)}"
            if isinstance(spec, list):
                for index, item in enumerate(spec):
                    check_entry(group, f"{prefix}/{index}", item)
            else:
                check_entry(group, prefix, spec)


def main() -> int:
    if len(sys.argv) > 1 and sys.argv[1] in ("init", "validate", "build", "sim"):
        from firmware.external_project import main as project_main
        return project_main(sys.argv[1:], contract_errors)
    args = parse_args()
    root = Path(__file__).resolve().parents[1]
    if getattr(args, "validate_only", False):
        try:
            errors = contract_errors(root, args.validate_only if isinstance(args.validate_only, Path) else None)
        except ImportError:
            errors = [dict(file="board.schema.json", path="", code="DEPENDENCY",
                           message="Draft 2020-12 validator unavailable.",
                           hint="Install with python3 -m pip install 'jsonschema>=4.10,<5'.")]
        print(json.dumps(errors))
        return 2 if errors else 0
    try:
        boards = load_boards(root)
        if args.list_boards:
            for board in boards:
                variants = ",".join(
                    f"{item['name']}:{item.get('interaction_profile', 'product')}/"
                    f"{item.get('layout_profile', 'product')}"
                    for item in board.data["variants"]
                )
                print(
                    f"{board.id:<42} {board.data['platform']:<7} {board.data['target']:<8} "
                    f"variants={variants} project={board.project_dir}"
                )
            return 0
        if args.validate:
            print(f"validated {len(boards)} board manifests")
            return 0

        # Keep firmware order stable and defer targets that need optional local SDKs.
        deferred = {"byle": 1, "linux": 2}
        selected = (sorted(boards, key=lambda b: deferred.get(b.data["platform"], 0))
                    if args.all else [find_board(boards, args.board)])
        if args.all and args.variant:
            raise ManifestError("--variant can only be used with --board")
        if args.release and args.dry_run:
            raise ManifestError("--release cannot be combined with --dry-run")

        failures: list[tuple[str, int]] = []
        effective_release = args.release or os.environ.get("XIAOTAI_BUILD_PROFILE") == "release"
        for index, board in enumerate(selected):
            linux = board.data["platform"] == "linux"
            byle = board.data["platform"] == "byle"
            if byle and effective_release:
                if args.all:
                    print(f"Skipping {board.id}: Byle supports diagnostic links only.")
                    continue
                raise ManifestError("Byle supports diagnostic links only")
            if linux and effective_release and args.all:
                print(f"Skipping {board.id}: Linux application builds are local only.")
                continue
            if index:
                print()
            variant = args.variant or board.default_variant()
            override = getattr(args, "product", None)
            out_dir = getattr(args, "out", None)
            factory_updater = getattr(args, "factory_updater", None)
            cli_tirtc = getattr(args, "tirtc_dir", None)
            wake = getattr(args, "wake", None)
            if wake and getattr(board, "project_dir", None) != board_registry.GENERIC_APP:
                raise ManifestError("--kws-xiaozhi requires a shared ESP-IDF board")
            resolved_product = None
            if byle:
                if cli_tirtc is not None:
                    raise ManifestError("--tirtc-dir requires a schema 2 ESP-IDF board")
                override = override or board_registry.default_product(board)
            if override is not None:
                import generate_3_0_config as gen

                _, resolved_product = gen.validate(root, board.manifest_path, root / override)
                # validate() checks repository products. Beken also keys external builds by directory.
                if board.project_dir == board_registry.BEKEN_APP and resolved_product["id"] != override.parent.name:
                    raise ManifestError("--product directory must match the product ID")
                if byle:
                    # Check the same product projection on dry runs before publishing a command.
                    gen.render(root, board.manifest_path, root / override, variant=variant)
            if effective_release and getattr(board, "project_dir", None) == board_registry.GENERIC_APP:
                import build_3_0

                updater_src = factory_updater
                if updater_src is None:
                    adjacent = board.manifest_path.with_name("factory") / "c6-updater.img"
                    if adjacent.is_file():
                        updater_src = adjacent
                build_3_0.check_factory_updater_policy(board.data, updater_src, release=True)
            tirtc_sdk = None
            tirtc_entry = None
            tirtc_source = "unsupported"
            tirtc_warned = False
            if board.data.get("platform") == "esp-idf" and board.data.get("schema_version") == 2:
                profile_dir = None
                if getattr(board, "project_dir", None) == board_registry.GENERIC_APP:
                    import build_3_0

                    target_name = board.data.get("target")
                    if target_name in build_3_0.PROFILES:
                        profile_dir = build_3_0.IDF / build_3_0.PROFILES[target_name]
                else:
                    profile_dir = board.project_path(root)
                tirtc_sdk, tirtc_entry, tirtc_source = tirtc_policy.resolve_tirtc_dir(
                    root, board.data, cli_tirtc_dir=cli_tirtc, env=os.environ, profile_dir=profile_dir
                )
                if resolved_product is None and getattr(board, "manifest_path", None) is not None:
                    import generate_3_0_config as gen

                    _, resolved_product = gen.validate(
                        root, board.manifest_path, root / (override or Path(board_registry.COMPANION))
                    )
                if resolved_product is not None:
                    warned_features = tirtc_policy.check_tirtc_policy(
                        board.data, resolved_product, tirtc_sdk, tirtc_entry, release=effective_release
                    )
                    tirtc_warned = bool(warned_features)
            elif cli_tirtc is not None and str(cli_tirtc) != "":
                raise ManifestError(f"--tirtc-dir requires a schema 2 ESP-IDF board (got {board.id})")
            tirtc_arg: Path | str | None = (
                "" if tirtc_source == "disabled" else tirtc_sdk
            )
            if (
                wake or out_dir is not None
                or factory_updater is not None
                or tirtc_arg is not None
                or (linux and effective_release)
                or (effective_release and getattr(board, "project_dir", None) == board_registry.GENERIC_APP)
            ):
                command, cwd = print_build(
                    root, board, variant, override, out=out_dir, factory_updater=factory_updater,
                    tirtc_dir=tirtc_arg, release=effective_release, wake=wake,
                )
            else:
                command, cwd = print_build(root, board, variant, override)
            if args.dry_run:
                continue
            if board.data["platform"] == "beken" and board.data["schema_version"] == 2:
                import generate_3_0_config as gen

                product = override or Path(board_registry.COMPANION)
                work = board_registry.beken_build_dir(root, board, variant, product)
                drift = gen.run(root, board.manifest_path, root / product,
                                work / "generated", False)
                if drift:
                    raise ManifestError("; ".join(drift))
                version, _ = gen.firmware_version(root)
            elif linux or byle:
                version = (root / "VERSION").read_text(encoding="ascii").strip()
            else:
                version = read_board_version(root, board.id)
            label = "product-version" if board.data["platform"] == "beken" else "firmware-version"
            print(f"{label}: {version}")
            is_generic_esp = (
                board.data["platform"] == "esp-idf"
                and getattr(board, "project_dir", None) == board_registry.GENERIC_APP
            )
            is_esp = board.data["platform"] == "esp-idf" and not is_generic_esp
            if is_generic_esp and not os.environ.get("IDF_PATH"):
                if command and command[0] == sys.executable:
                    command = [
                        "bash", "-c",
                        'XIAOTAI_PRODUCT_VERSION="$2" source "$1" && shift 2 && exec python3 "$@"',
                        "xiaotai-build", str(root / "tools/activate_esp_idf.sh"), str(version), *command[1:],
                    ]
                else:
                    command = [
                        "bash", "-c",
                        'XIAOTAI_PRODUCT_VERSION="$2" source "$1" && shift 2 && exec "$@"',
                        "xiaotai-build", str(root / "tools/activate_esp_idf.sh"), str(version), *command,
                    ]
            elif is_esp:
                command = ["bash", "-c", 'XIAOTAI_PRODUCT_VERSION="$2" source "$1" && shift 2 && exec "$IDF_PATH/tools/idf.py" "$@"',
                           "xiaotai-build", str(root / "tools/activate_esp_idf.sh"), str(version), *command[1:]]
            reservation = reserve_esp_build(cwd, str(version)) if is_esp else nullcontext()
            with reservation as identity:
                if is_esp:
                    print(f"build-version: {identity}")
                    prepare_dependency_lock(cwd)
                    if tirtc_policy.prune_stale_tirtc_sdkconfig(cwd, tirtc_sdk):
                        print(f"refreshed stale sdkconfig for TiRTC in {cwd.relative_to(root)}")
                child_env = build_environment(effective_release)
                if is_esp:
                    child_env.pop("XIAOTAI_TIRTC_DIR", None)
                if tirtc_warned and is_generic_esp:
                    child_env["_XIAOTAI_TIRTC_WARNED"] = "1"
                try:
                    return_code = subprocess.run(
                        command,
                        cwd=cwd,
                        check=False,
                        env=child_env,
                    ).returncode
                finally:
                    if is_esp and normalize_dependency_lock(cwd):
                        print(f"normalized: {cwd.relative_to(root) / 'dependencies.lock'}")
            if return_code:
                failures.append((board.id, return_code))
                if not args.keep_going:
                    return return_code

        if failures:
            print("failed boards:", file=sys.stderr)
            for board_id, return_code in failures:
                print(f"  {board_id}: exit {return_code}", file=sys.stderr)
            return 1
        return 0
    except (ManifestError, ValueError) as exc:
        print(f"build selection failed: {exc}", file=sys.stderr)
        return 2
    except FileNotFoundError as exc:
        print(f"build tool not found: {exc.filename}", file=sys.stderr)
        return 127


if __name__ == "__main__":
    from generate_3_0_config import utf8_output

    utf8_output()
    raise SystemExit(main())
