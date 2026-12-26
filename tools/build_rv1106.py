#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build a local first-install kit for Luckfox Pico Ultra W (eMMC 250607)."""
from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile

from build_linux import dependency_cache
from linux_inputs import prepare_tirtc

ROOT = Path(__file__).resolve().parents[1]
PROFILE = ROOT / "port/linux/rv1106"
CACHE = dependency_cache("rv1106")
sys.path.insert(0, str(PROFILE / "tools"))
import setup_sdk  # noqa: E402


def build_usb(dist: Path, env: dict, basic: bool, rknn: Path | None) -> Path:
    """Publish only after both the native package and the stock-image kit pass inspection."""
    dist.mkdir(parents=True, exist_ok=True)
    output = dist / "xiaotai-ultra-w.zip"
    label = "xt3-ultra-w-basic" if basic else "xt3-ultra-w-voice-r2"
    if rknn:
        label += "-rknn"
    with tempfile.TemporaryDirectory(dir=dist) as temp:
        stage = Path(temp)
        cmd = [sys.executable, ROOT / "tools/build_linux.py",
               "--board", ROOT / "boards/luckfox/pico-ultra-w/board.json",
               "--product", ROOT / "products/companion/product.json",
               "--package", label, "--package-dir", stage]
        if not basic:
            cmd += ["--kws-voice-r2", "--rga"]
        if rknn:
            cmd += ["--rknn-include", rknn]
        print(f"[2/3] Building {label} and verifying its dependencies", flush=True)
        subprocess.run(cmd, cwd=ROOT, env=env, check=True)
        print("[3/3] Preparing the Windows USB installer", flush=True)
        subprocess.run([sys.executable, PROFILE / "scripts/pack_usb.py", "--sdk", env["SDK_ROOT"],
                        "--package", stage / (label + ".tar"), "--output", stage / output.name],
                       cwd=ROOT, env=env, check=True)
        (stage / output.name).replace(output)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, default=os.environ.get("SDK_ROOT") or Path.home() / "luckfox-pico",
                        help="built Luckfox SDK (default: SDK_ROOT or ~/luckfox-pico)")
    parser.add_argument("--basic", action="store_true", help="skip Voice R2, RGA and RKNN")
    parser.add_argument("--rknn-include", type=Path, help="optional authorized directory containing rknn_api.h")
    args = parser.parse_args()
    sdk_root = args.sdk.expanduser().resolve()
    if not sdk_root.is_dir():
        parser.error(f"Set SDK_ROOT or --sdk to the built Luckfox SDK. Directory missing: {sdk_root}")
    if not sys.platform.startswith("linux"):
        parser.error("Use a Linux host with the Luckfox cross-toolchain.")
    if args.basic and args.rknn_include:
        parser.error("--basic cannot be combined with --rknn-include")
    import fcntl

    env = os.environ.copy()
    # Keep existing offline builds working. The renderer only knows the UI setting.
    if env.get("XIAOTAI_RV1106_FONT"):
        env.setdefault("XIAOTAI_UI_FONT", env["XIAOTAI_RV1106_FONT"])
    env["SDK_ROOT"] = str(sdk_root)
    include = env.pop("RKNN_INCLUDE", "")
    rknn = args.rknn_include or (Path(include) if include and not args.basic else None)
    if rknn:
        rknn = rknn.expanduser().resolve()
        if not (rknn / "rknn_api.h").is_file():
            parser.error(f"Missing RKNN header: {rknn / 'rknn_api.h'}")
    try:
        print("[1/3] Checking the Luckfox SDK and TiRTC", flush=True)
        setup_sdk.check_luckfox(sdk_root)
        CACHE.mkdir(parents=True, exist_ok=True)
        with (CACHE / "usb-build.lock").open("a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            rtc = Path(env["TIRTC"]).expanduser().resolve() if env.get("TIRTC") else prepare_tirtc(CACHE)
            env["TIRTC"] = str(rtc)
            package = build_usb(PROFILE / "dist", env, args.basic, rknn)
            print("Use the board system CA at /etc/ssl/certs/ca-certificates.crt")
            print(f"Local USB kit: {package}\nSHA-256: {hashlib.sha256(package.read_bytes()).hexdigest()}")
    except BlockingIOError:
        parser.error("Another Ultra W build is already running.")
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError, tarfile.TarError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
