#!/usr/bin/env python3
"""Prepare the pinned LVGL sources and check an external, built RV1106 SDK."""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BASELINE = json.loads((ROOT / "third_party/firmware-baseline.json").read_text("utf-8"))
LVGL = json.loads((ROOT / "third_party/lvgl-sources.json").read_text("utf-8"))
TARGET = Path(os.environ.get("XT_LVGL_DIR", ROOT / ".deps/lvgl"))
TOOL = "arm-rockchip830-linux-uclibcgnueabihf"
SYSROOT = "sysdrv/source/buildroot/buildroot-2023.02.6/output/host/arm-buildroot-linux-uclibcgnueabihf/sysroot"


def check_lvgl(directory):
    expected = {f["path"] for f in LVGL["files"]}
    actual = {p.relative_to(directory).as_posix() for p in directory.rglob("*") if p.is_file()}
    if actual != expected:
        raise ValueError("LVGL file list differs from the pinned source manifest")
    for f in LVGL["files"]:
        path = directory / f["path"]
        data = path.read_bytes()
        blob = b"blob " + str(len(data)).encode("ascii") + b"\0" + data
        if path.is_symlink() or hashlib.sha1(blob).hexdigest() != f["sha"]:
            raise ValueError(f"LVGL source mismatch: {f['path']}")


def prepare_lvgl(check_only, local):
    if TARGET.exists() or check_only:
        check_lvgl(TARGET)
        return
    TARGET.parent.mkdir(parents=True, exist_ok=True)
    # Stage beside the destination. Failed downloads/checks never replace a user's tree.
    with tempfile.TemporaryDirectory(dir=TARGET.parent) as tmp:
        stage = Path(tmp) / "lvgl"
        stage.mkdir()
        if local:
            for f in LVGL["files"]:
                dest = stage / f["path"]
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(local / f["path"], dest)
        else:
            commit = LVGL["commit"]
            url = f"https://codeload.github.com/lvgl/lvgl/tar.gz/{commit}"
            archive = Path(tmp) / "lvgl.tar.gz"
            print(f"Downloading LVGL from {url}", flush=True)
            with urllib.request.urlopen(url, timeout=90) as response, archive.open("wb") as out:
                shutil.copyfileobj(response, out)
            with tarfile.open(archive, "r:gz") as tar:
                for f in LVGL["files"]:
                    member = tar.getmember(f"lvgl-{commit}/{f['path']}")
                    if not member.isfile() or member.size != f["size"]:
                        raise ValueError(f"Unexpected LVGL archive member: {member.name}")
                    dest = stage / f["path"]
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    with tar.extractfile(member) as src, dest.open("wb") as out:
                        shutil.copyfileobj(src, out)
        check_lvgl(stage)
        stage.rename(TARGET)


def check_archive(readelf, archive):
    result = subprocess.run([str(readelf), "-h", str(archive)], capture_output=True,
                            text=True, env={**os.environ, "LC_ALL": "C"})
    classes = set(re.findall(r"^\s*Class:\s*(\S+)", result.stdout, re.MULTILINE))
    machines = set(re.findall(r"^\s*Machine:[ \t]*(.+?)\s*$", result.stdout, re.MULTILINE))
    if result.returncode or classes != {"ELF32"} or machines != {"ARM"}:
        raise ValueError(f"TiRTC must be a 32-bit ARM archive. Check the RV1103 gcc830 package: {archive}")


TIRTC_MANIFEST = ROOT / "third_party/tirtc-rv1103-2.3.0.sha256"
TIRTC_INPUTS = {"lib/libTiRTC.a", "include/tirtc/basedef.h", "include/tirtc/tgtrp.h",
                "include/tirtc/tiRTC.h", "include/tirtc/tiRTC_stat.h"}


def check_tirtc_inputs(tirtc, manifest):
    required = TIRTC_INPUTS
    seen = set()
    for line in manifest.read_text(encoding="ascii").splitlines():
        match = re.fullmatch(r"([0-9a-fA-F]{64}) [ *](.+)", line)
        if not match or match[2] not in required or match[2] in seen:
            raise ValueError(f"Invalid TiRTC SHA-256 manifest entry in {manifest}: {line}")
        digest, name = match.groups()
        seen.add(name)
        if hashlib.sha256((tirtc / name).read_bytes()).hexdigest() != digest.lower():
            raise ValueError(f"TiRTC input checksum mismatch: {name} (manifest: {manifest})")
        if name == "lib/libTiRTC.a":
            archive_digest = digest.lower()
    if seen != required:
        raise ValueError(f"TiRTC SHA-256 manifest missing: {', '.join(sorted(required - seen))}")
    return archive_digest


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


def check_sdk(sdk, tirtc, manifest):
    revision = check_luckfox(sdk)
    digest = check_tirtc_inputs(tirtc, manifest)
    archive = tirtc / "lib/libTiRTC.a"
    check_archive(sdk / f"tools/linux/toolchain/{TOOL}/bin/{TOOL}-readelf", archive)
    print(f"Luckfox {revision}\nTiRTC archive SHA256 {digest}\nTiRTC manifest {manifest}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk-dir", type=Path, default=Path(os.environ.get("SDK_ROOT", ROOT.parent / "luckfox-pico")))
    parser.add_argument("--tirtc-dir", type=Path, default=Path(os.environ.get("TIRTC", ROOT.parent / "tirtc-rv1103")))
    parser.add_argument("--lvgl-source", type=Path, help="optional local copy of the pinned LVGL sources")
    parser.add_argument("--check", action="store_true", help="verify existing inputs without fetching or writing")
    args = parser.parse_args()
    check_sdk(args.sdk_dir.resolve(), args.tirtc_dir.resolve(), TIRTC_MANIFEST)
    prepare_lvgl(args.check, args.lvgl_source)
    print("Board configuration, SDK inputs and pinned LVGL files verified.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, tarfile.TarError) as exc:
        sys.exit(f"Setup failed: {exc}")
