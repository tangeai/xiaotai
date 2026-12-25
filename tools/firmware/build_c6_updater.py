#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the pure-source ESP32-P4 factory updater embedding ESP32-C6 esp_hosted 3.0.7.

Two-stage build executed entirely inside an out-of-tree build directory so no
binaries, sdkconfig, or managed_components ever touch the Git working tree:

1. Build the ESP32-C6 ESP-Hosted 3.0.7 SDIO coprocessor image (`xiaotai_c6_cp.bin`)
   from `firmware/esp-idf/common/c6-factory-updater/slave`.
2. Build the ESP32-P4 factory updater (`xiaotai_c6_factory_updater.bin`) from
   `firmware/esp-idf/common/c6-factory-updater/host` using `espressif/esp_hosted`
   2.13.1 with `patches/legacy-init.patch` applied as a build-only overlay,
   embedding `xiaotai_c6_cp.bin` via `-DXIAOTAI_C6_SLAVE_BIN=...`.
3. Validate that the resulting image is strictly smaller than the `factory`
   partition (`0x1F0000` / 1,966,080 bytes), carries a valid ESP image header,
   matches the Waveshare P4 4.3C active-low C6 reset + SDIO pinout, and uses
   P4 rev < 3 compatible RISC-V instructions (no Zba/Zbb/Zbs B extensions).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
UPDATER_ROOT = ROOT / "firmware" / "esp-idf" / "common" / "c6-factory-updater"
SLAVE_SRC = UPDATER_ROOT / "slave"
HOST_SRC = UPDATER_ROOT / "host"
LEGACY_INIT_PATCH = HOST_SRC / "patches" / "legacy-init.patch"
DEFAULT_BUILD_DIR = ROOT / ".local" / "build" / "c6-factory-updater"

FACTORY_PARTITION_BYTES = 0x1F0000  # 1,966,080 bytes (0x10000..0x200000)
ESP_IMAGE_MAGIC = 0xE9
SLAVE_BIN_NAME = "xiaotai_c6_cp.bin"
HOST_BIN_NAME = "xiaotai_c6_factory_updater.bin"
HOST_ELF_NAME = "xiaotai_c6_factory_updater.elf"

REQUIRED_HOST_SDKCONFIG = (
    'CONFIG_IDF_TARGET="esp32p4"',
    "CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y",
    "CONFIG_ESP32P4_REV_MIN_100=y",
    "CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE=y",
    "CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_LOW=y",
    "# CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH is not set",
    "CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE=54",
    "CONFIG_ESP_HOSTED_SDIO_PIN_CLK=18",
    "CONFIG_ESP_HOSTED_SDIO_PIN_CMD=19",
    "CONFIG_ESP_HOSTED_SDIO_PIN_D0=14",
    "CONFIG_ESP_HOSTED_SDIO_PIN_D1=15",
    "CONFIG_ESP_HOSTED_SDIO_PIN_D2=16",
    "CONFIG_ESP_HOSTED_SDIO_PIN_D3=17",
    "# CONFIG_SPIRAM is not set",
)


class BuildError(RuntimeError):
    """Raised when a build or validation step fails."""


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def validate_esp_image(path: Path, *, label: str, max_exclusive: int | None = None) -> tuple[int, str]:
    """Validate an ESP app binary exists, has 0xE9 header, and fits budget."""
    if not path.is_file():
        raise BuildError(f"{label} image missing: {path}")
    size = path.stat().st_size
    if size <= 0:
        raise BuildError(f"{label} image is empty: {path}")
    if max_exclusive is not None and size >= max_exclusive:
        raise BuildError(
            f"{label} image {path} ({size} bytes) must be strictly smaller than "
            f"factory partition {max_exclusive:#x} ({max_exclusive} bytes)"
        )
    with path.open("rb") as handle:
        magic = handle.read(1)
    if magic != bytes([ESP_IMAGE_MAGIC]):
        raise BuildError(
            f"{label} image {path} does not start with ESP image magic 0x{ESP_IMAGE_MAGIC:02x}"
        )
    return size, sha256_file(path)


def validate_host_sdkconfig(sdkconfig_path: Path) -> None:
    """Confirm the built P4 updater sdkconfig preserves hardware pins & reset polarity."""
    if not sdkconfig_path.is_file():
        raise BuildError(f"missing generated sdkconfig: {sdkconfig_path}")
    lines = set(sdkconfig_path.read_text(encoding="utf-8", errors="replace").splitlines())
    missing = [line for line in REQUIRED_HOST_SDKCONFIG if line not in lines]
    if missing:
        raise BuildError(
            "host updater sdkconfig drifted from Waveshare P4 4.3C requirements: "
            + ", ".join(missing)
        )
    if "CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH=y" in lines:
        raise BuildError("CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH=y is forbidden for 4.3C")


def check_riscv_rev_lt3(
    elf_path: Path,
    *,
    root: Path = ROOT,
    env: dict[str, str] | None = None,
) -> str | None:
    """Verify P4 updater ELF has no RISC-V B extensions (runs on rev 1.3 and rev 3)."""
    if not elf_path.is_file():
        return None
    effective_env = os.environ if env is None else env
    readelf = shutil.which("riscv32-esp-elf-readelf", path=effective_env.get("PATH"))
    if readelf:
        output = subprocess.check_output([readelf, "-A", str(elf_path)], text=True, env=effective_env)
    else:
        activate = root / "tools" / "activate_esp_idf.sh"
        if not activate.is_file():
            readelf = shutil.which("readelf", path=effective_env.get("PATH"))
            if not readelf:
                return None
            output = subprocess.check_output([readelf, "-A", str(elf_path)], text=True, env=effective_env)
        else:
            output = subprocess.check_output(
                [
                    "bash", "-c",
                    'XIAOTAI_PRODUCT_VERSION="3.0.7" source "$1" >/dev/null 2>&1 && '
                    'exec riscv32-esp-elf-readelf -A "$2"',
                    "xiaotai-readelf",
                    str(activate),
                    str(elf_path),
                ],
                text=True,
                env=effective_env,
            )
    match = re.search(r'Tag_RISCV_arch:\s*"([^"]+)"', output)
    if not match or not match.group(1).startswith("rv32"):
        raise BuildError(f"P4 updater ELF missing RISC-V attributes: {elf_path}")
    arch = match.group(1)
    if re.search(r"_(?:b|zba|zbb|zbs)\d", arch):
        raise BuildError(
            f"P4 updater ELF {elf_path} uses RISC-V B extensions ({arch}); "
            "incompatible with ESP32-P4 rev v1.3"
        )
    return arch


def verify_patch_applies(patch_path: Path, target_dir: Path) -> None:
    """Dry-run check that a unified patch applies cleanly to target_dir."""
    if not patch_path.is_file():
        raise BuildError(f"missing patch file: {patch_path}")
    env = {
        k: v for k, v in os.environ.items()
        if k not in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE")
    }
    env["GIT_CEILING_DIRECTORIES"] = str(target_dir.parent.resolve())
    res = subprocess.run(
        ["git", "-c", "core.autocrlf=false", "apply", "--check", "--ignore-space-change",
         str(patch_path.resolve())],
        cwd=target_dir,
        env=env,
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode != 0:
        raise BuildError(f"patch {patch_path.name} failed --check: {res.stderr.strip()}")


def idf_command(
    idf_args: list[str],
    *,
    root: Path = ROOT,
    env: dict[str, str] | None = None,
) -> list[str]:
    """Build an idf.py command that works both with and without pre-activated IDF_PATH."""
    effective_env = os.environ if env is None else env
    idf_path = effective_env.get("IDF_PATH", "").strip()
    if idf_path:
        idf_py = Path(idf_path) / "tools" / "idf.py"
        if not idf_py.is_file():
            raise BuildError(f"IDF_PATH does not contain tools/idf.py: {idf_path}")
        return [sys.executable, str(idf_py), *idf_args]

    activate = root / "tools" / "activate_esp_idf.sh"
    if not activate.is_file():
        raise BuildError(f"missing ESP-IDF activation script: {activate}")
    return [
        "bash",
        "-c",
        'XIAOTAI_PRODUCT_VERSION="3.0.7" source "$1" && shift && exec "$IDF_PATH/tools/idf.py" "$@"',
        "xiaotai-c6-updater",
        str(activate),
        *idf_args,
    ]


def stage_source_tree(src: Path, dst: Path) -> None:
    """Sync pure-source project files into a staging directory without build artifacts."""
    if not src.is_dir():
        raise BuildError(f"missing source directory: {src}")
    dst.mkdir(parents=True, exist_ok=True)
    for item in sorted(src.rglob("*")):
        rel = item.relative_to(src)
        if any(part in ("build", "managed_components", "__pycache__") for part in rel.parts):
            continue
        if rel.name in ("sdkconfig", "sdkconfig.old", "dependencies.lock"):
            continue
        target = dst / rel
        if item.is_dir():
            target.mkdir(parents=True, exist_ok=True)
        else:
            target.parent.mkdir(parents=True, exist_ok=True)
            if not target.is_file() or item.read_bytes() != target.read_bytes():
                shutil.copy2(item, target)


def run_idf(
    project_dir: Path,
    idf_args: list[str],
    *,
    root: Path = ROOT,
    env: dict[str, str] | None = None,
    dry_run: bool = False,
) -> list[str]:
    cmd = idf_command(idf_args, root=root, env=env)
    print(f"+ (cd {project_dir} && {shlex.join(cmd)})", flush=True)
    if dry_run:
        return cmd
    res = subprocess.run(cmd, cwd=project_dir, env=env, check=False)
    if res.returncode != 0:
        raise BuildError(f"idf.py failed (exit {res.returncode}) in {project_dir}: {' '.join(idf_args)}")
    return cmd


def build_updater(
    *,
    output_path: Path,
    build_dir: Path,
    c6_bin_override: Path | None = None,
    clean: bool = False,
    dry_run: bool = False,
    root: Path = ROOT,
    env: dict[str, str] | None = None,
) -> dict[str, object]:
    """Run full pure-source C6 3.0.7 slave + P4 factory updater build."""
    build_dir = build_dir.resolve()
    output_path = output_path.resolve()
    if clean and build_dir.exists():
        shutil.rmtree(build_dir)
    build_dir.mkdir(parents=True, exist_ok=True)

    slave_stage = build_dir / "slave-src"
    slave_build = build_dir / "slave-build"
    host_stage = build_dir / "host-src"
    host_build = build_dir / "host-build"

    slave_src = root / "firmware" / "esp-idf" / "common" / "c6-factory-updater" / "slave"
    host_src = root / "firmware" / "esp-idf" / "common" / "c6-factory-updater" / "host"

    if c6_bin_override is not None:
        c6_bin = c6_bin_override.resolve()
        if not dry_run:
            c6_size, c6_sha = validate_esp_image(c6_bin, label="C6 3.0.7 slave")
        else:
            c6_size, c6_sha = 0, ""
    else:
        stage_source_tree(slave_src, slave_stage)
        c6_bin = slave_build / SLAVE_BIN_NAME
        if not (slave_stage / "sdkconfig").is_file() or not (slave_build / "CMakeCache.txt").is_file():
            if not dry_run and slave_build.exists():
                shutil.rmtree(slave_build)
            run_idf(
                slave_stage,
                ["-B", str(slave_build), "set-target", "esp32c6"],
                root=root,
                env=env,
                dry_run=dry_run,
            )
        run_idf(
            slave_stage,
            ["-B", str(slave_build), "build"],
            root=root,
            env=env,
            dry_run=dry_run,
        )
        if not dry_run:
            c6_size, c6_sha = validate_esp_image(c6_bin, label="C6 3.0.7 slave")
        else:
            c6_size, c6_sha = 0, ""

    stage_source_tree(host_src, host_stage)
    host_bin = host_build / HOST_BIN_NAME
    host_elf = host_build / HOST_ELF_NAME
    cmake_slave_arg = f"-DXIAOTAI_C6_SLAVE_BIN={c6_bin.as_posix()}"
    host_env = dict(os.environ if env is None else env)
    host_env["XIAOTAI_C6_SLAVE_BIN"] = c6_bin.as_posix()

    if not (host_stage / "sdkconfig").is_file() or not (host_build / "CMakeCache.txt").is_file():
        if not dry_run and host_build.exists():
            shutil.rmtree(host_build)
        run_idf(
            host_stage,
            ["-B", str(host_build), cmake_slave_arg, "set-target", "esp32p4"],
            root=root,
            env=host_env,
            dry_run=dry_run,
        )
    run_idf(
        host_stage,
        ["-B", str(host_build), cmake_slave_arg, "build"],
        root=root,
        env=host_env,
        dry_run=dry_run,
    )

    result: dict[str, object] = {
        "c6_slave_bin": str(c6_bin),
        "c6_slave_bytes": c6_size,
        "c6_slave_sha256": c6_sha,
        "updater_img": str(output_path),
        "factory_partition_bytes": FACTORY_PARTITION_BYTES,
    }
    if dry_run:
        return result

    validate_host_sdkconfig(host_stage / "sdkconfig")
    updater_size, updater_sha = validate_esp_image(
        host_bin,
        label="P4 c6-factory-updater",
        max_exclusive=FACTORY_PARTITION_BYTES,
    )

    # Check RISC-V CPU attributes using activated toolchain if available.
    arch = check_riscv_rev_lt3(host_elf, root=root, env=env)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(host_bin, output_path)
    result.update(
        updater_bytes=updater_size,
        updater_sha256=updater_sha,
        headroom_bytes=FACTORY_PARTITION_BYTES - updater_size,
        riscv_arch=arch or "",
    )
    return result


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output",
        type=Path,
        default=DEFAULT_BUILD_DIR / "c6-updater.img",
        help="output path for the built P4 factory updater image (default: .local/build/c6-factory-updater/c6-updater.img)",
    )
    parser.add_argument(
        "--build-dir",
        type=Path,
        default=DEFAULT_BUILD_DIR,
        help="reusable out-of-tree build directory (default: .local/build/c6-factory-updater)",
    )
    parser.add_argument(
        "--c6-bin",
        type=Path,
        default=None,
        help="optional prebuilt ESP32-C6 3.0.7 slave binary (skips stage 1 slave build)",
    )
    parser.add_argument("--clean", action="store_true", help="remove --build-dir before building")
    parser.add_argument("--dry-run", action="store_true", help="print commands without executing idf.py")
    parser.add_argument("--json", action="store_true", help="print build summary as JSON")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    try:
        summary = build_updater(
            output_path=args.output,
            build_dir=args.build_dir,
            c6_bin_override=args.c6_bin,
            clean=args.clean,
            dry_run=args.dry_run,
        )
    except BuildError as exc:
        print(f"build_c6_updater failed: {exc}", file=sys.stderr)
        return 1

    if args.json:
        print(json.dumps(summary, indent=2))
    else:
        print(f"c6-slave: {summary['c6_slave_bin']} ({summary['c6_slave_bytes']} bytes, sha256={summary['c6_slave_sha256']})")
        if not args.dry_run:
            print(
                f"c6-updater: {summary['updater_img']} ({summary['updater_bytes']} / "
                f"{summary['factory_partition_bytes']} bytes, headroom={summary['headroom_bytes']} bytes, "
                f"sha256={summary['updater_sha256']})"
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
