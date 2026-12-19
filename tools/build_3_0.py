#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Stage one isolated IDF 6.1 project from hardware + product; never flash."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

import generate_3_0_config as gen

IDF = gen.ROOT / "firmware/esp-idf"
# Chip profiles pin IDF dependencies, flash layout, memory and ABI settings.
PROFILES = {
    "esp32c3": "xmini-c3-xiaotai",
    "esp32p4": "waveshare-p4-xiaotai",
    "esp32s3": "szpi-s3-xiaotai",
    "esp32s31": "mosaico-s31-xiaotai",
}


def stage(board_path: Path, product: Path, out: Path, sdk: Path | None):
    board, _ = gen.validate(gen.ROOT, board_path, product)
    target = board["target"]
    if board["platform"] != "esp-idf" or target not in PROFILES:
        raise gen.ConfigError("no IDF profile for this platform/target")
    profile = IDF / target / PROFILES[target]
    if sdk and (not sdk.is_dir() or not (profile / "sdkconfig.tirtc").is_file()):
        raise gen.ConfigError("missing or unsupported TiRTC package")
    wiring = board.get("wiring")
    if not wiring and not any(board_path.resolve() == (gen.ROOT / b).resolve() and
                              (gen.ROOT / o).parent == profile for b, _, o in gen.TARGETS):
        raise gen.ConfigError("new boards require wiring")
    if wiring and board["resources"]["flash_bytes"] != 16 * 1024 * 1024:
        raise gen.ConfigError("the current flash profiles require 16 MiB")
    if out.exists() and (not out.is_dir() or any(out.iterdir())):
        raise gen.ConfigError("--out must be a new or empty directory (avoid stale sdkconfig)")
    project = out / "project"
    generated = project / "generated"
    drift = gen.run(gen.ROOT, board_path, product, generated, False)
    if drift:
        raise gen.ConfigError("; ".join(drift))
    shutil.copyfile(IDF / "app/CMakeLists.txt", project / "CMakeLists.txt")
    for name in ("partitions.csv", "dependencies.lock", "sdkconfig.defaults", "sdkconfig.tirtc"):
        if (profile / name).is_file():
            shutil.copyfile(profile / name, project / name)
    if wiring and "sdio" in wiring["buses"]:
        # Hosted consumes SDIO pins via Kconfig rather than its factory.
        bus = wiring["buses"]["sdio"]
        pins = {"RESET_GPIO": bus["reset_pin"], "SDIO_PIN_CLK": bus["clk_pin"], "SDIO_PIN_CMD": bus["cmd_pin"]}
        pins.update({f"SDIO_PIN_D{i}": pin for i, pin in enumerate(bus["data_pins"])})
        defaults = project / "sdkconfig.defaults"
        settings = {"CONFIG_ESP_HOSTED_HOST_" + k: v for k, v in pins.items()}
        lines = [line for line in defaults.read_text(encoding="utf-8").splitlines()
                 if line.partition("=")[0] not in settings]
        lines.extend(f"{key}={value}" for key, value in settings.items())
        defaults.write_text("\n".join(lines) + "\n", encoding="utf-8")
    main = project / "main"
    main.mkdir()
    for name in ("Kconfig.projbuild", "idf_component.yml"):
        shutil.copyfile(profile / "main" / name, main / name)
    if wiring:
        shutil.copyfile(IDF / "app/main/CMakeLists.txt", main / "CMakeLists.txt")
        shutil.copyfile(IDF / "app/main/main.c", main / "main.c")
        if wiring.get("hooks"):
            shutil.copyfile(board_path.with_name("board_hooks.c"), main / "board_hooks.c")
    else:
        for name in ("CMakeLists.txt", "main.c", "boot_contract.h", "boot_contract.c"):
            if (profile / "main" / name).is_file():
                shutil.copyfile(profile / "main" / name, main / name)
    return target, project


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", type=Path, required=True)
    parser.add_argument("--product", type=Path, required=True)
    parser.add_argument("--out", type=Path, help="empty directory; default: a fresh temporary directory")
    parser.add_argument("--tirtc-dir", type=Path)
    parser.add_argument("--generate-only", action="store_true")
    args = parser.parse_args()
    out = args.out.resolve() if args.out else Path(tempfile.mkdtemp(prefix="xiaotai-"))
    print(f"Output: {out}", flush=True)
    sdk = args.tirtc_dir.resolve() if args.tirtc_dir else None
    try:
        target, project = stage(args.board, args.product, out, sdk)
    except (gen.ConfigError, OSError) as exc:
        parser.error(str(exc))
    if args.generate_only:
        return 0
    idf = Path(os.environ.get("IDF_PATH", "")) / "tools/idf.py"
    if not idf.is_file():
        parser.error("activate the ESP-IDF 6.1 environment first")
    env = os.environ.copy()
    env.pop("XIAOTAI_TIRTC_DIR", None)
    return subprocess.call([sys.executable, str(idf), "--preview", "-C", str(project), "-B", str(out / "build"),
                            f"-DIDF_TARGET={target}", f"-DXIAOTAI_ROOT={gen.ROOT.as_posix()}",
                            f"-DXIAOTAI_TIRTC_DIR={sdk.as_posix() if sdk else ''}", "build"], env=env)


if __name__ == "__main__":
    sys.exit(main())
