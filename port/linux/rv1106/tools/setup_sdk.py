#!/usr/bin/env python3
"""Check the pinned Luckfox SDK, board selection and target archive ABI."""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BASELINE = json.loads((ROOT / "third_party/firmware-baseline.json").read_text("utf-8"))
TOOL = "arm-rockchip830-linux-uclibcgnueabihf"
SYSROOT = "sysdrv/source/buildroot/buildroot-2023.02.6/output/host/arm-buildroot-linux-uclibcgnueabihf/sysroot"


def check_archive(readelf, archive):
    result = subprocess.run([str(readelf), "-h", str(archive)], capture_output=True,
                            text=True, env={**os.environ, "LC_ALL": "C"})
    classes = set(re.findall(r"^\s*Class:\s*(\S+)", result.stdout, re.MULTILINE))
    machines = set(re.findall(r"^\s*Machine:[ \t]*(.+?)\s*$", result.stdout, re.MULTILINE))
    if result.returncode or classes != {"ELF32"} or machines != {"ARM"}:
        raise ValueError(f"TiRTC must be a 32-bit ARM archive. Check the RV1103 gcc830 package: {archive}")


def check_luckfox(sdk):
    result = subprocess.run(["git", "-C", str(sdk), "rev-parse", "HEAD"],
                            capture_output=True, text=True)
    allowed = (BASELINE["sdk_gitee_commit"], BASELINE["sdk_corresponding_github_commit"])
    if result.returncode or result.stdout.strip() not in allowed:
        raise ValueError(f"Check --sdk-dir and the pinned Luckfox commit: {sdk}")
    selected = sdk / ".BoardConfig.mk"
    if not selected.is_file() or selected.read_bytes() != (sdk / BASELINE["board_config"]).read_bytes():
        raise ValueError("Select the Ultra / eMMC / Buildroot board configuration first (the RV1106 board guide)")
    for name in [f"tools/linux/toolchain/{TOOL}/bin/{TOOL}-gcc",
                 f"tools/linux/toolchain/{TOOL}/bin/{TOOL}-g++",
                 f"tools/linux/toolchain/{TOOL}/bin/{TOOL}-readelf",
                 f"{SYSROOT}/usr/include/openssl/ssl.h",
                 "output/out/media_out/lib/librockit.so", "output/out/media_out/lib/librkaiq.so",
                 "output/out/media_out/lib/libaec_bf_process.so", "output/out/media_out/lib/librkaudio_detect.so",
                 "output/out/media_out/share/vqefiles/config_aivqe.json"]:
        if not (sdk / name).is_file():
            raise ValueError(f"Missing SDK build output: {sdk / name}")
    roots = [sdk / SYSROOT / "usr/include", sdk / "output/out/media_out/include"]
    for header in ("curl/curl.h", "cjson/cJSON.h"):
        if not any((root / header).is_file() for root in roots):
            raise ValueError(f"Missing target header {header}; check the Buildroot packages in the RV1106 board guide")
    return result.stdout.strip()


def check_sdk(sdk, tirtc):
    revision = check_luckfox(sdk)
    archive = tirtc / "lib/libTiRTC.a"
    check_archive(sdk / f"tools/linux/toolchain/{TOOL}/bin/{TOOL}-readelf", archive)
    print(f"Luckfox {revision}, ARM archive verified")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk-dir", type=Path, default=Path(os.environ.get("SDK_ROOT", ROOT.parent / "luckfox-pico")))
    parser.add_argument("--tirtc-dir", type=Path, default=Path(os.environ.get("TIRTC", ROOT.parent / "tirtc-rv1103")))
    args = parser.parse_args()
    check_sdk(args.sdk_dir.resolve(), args.tirtc_dir.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError) as exc:
        sys.exit(f"Setup failed: {exc}")
