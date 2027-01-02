#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build one matrix entry in a fresh, disposable container checkout."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

import irisfw_package

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from firmware import board_registry
from firmware.firmware_version import read_repo_version
from firmware.release_verify import release_plan
import tirtc_sources

PUBLIC = ROOT / "public"
SYMBOLS = ROOT / "symbols"
WORK = Path("/tmp/firmware")


def run(*args):
    subprocess.run([sys.executable, *args], check=True)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def archive(directory, *names):
    for name in names:
        target = SYMBOLS / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(directory / name, target)


def merge(build, output):
    flash = json.loads((build / "flasher_args.json").read_text(encoding="utf-8"))
    segments = sorted((int(offset, 0), name) for offset, name in flash["flash_files"].items())
    if not segments:
        raise ValueError("empty flash_files")
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        image = Path(tmp) / output.name
        with image.open("xb") as stream:
            for offset, name in segments:
                gap = offset - stream.tell()
                if gap < 0 or gap > 32 * 1024 * 1024:
                    raise ValueError("invalid flash segment offset")
                segment = (build / name).read_bytes()
                if not segment:
                    raise ValueError(f"empty flash segment: {name}")
                stream.write(b"\xff" * gap)
                stream.write(segment)
        os.replace(image, output)


def esp(row, version):
    data = tirtc_sources.load()
    entry, _ = tirtc_sources.find(data, row["target"], "6.1.1")
    if not entry or not tirtc_sources.is_component(entry):
        raise ValueError("no pinned IDF 6.1.1 component")
    sdk = tirtc_sources.fetch(data, entry, Path("/tmp/tirtc"))
    args = ["tools/build.py", "--board", row["board_id"], "--release", "--out", WORK, "--tirtc-dir", sdk]
    if row["needs_factory_updater"]:
        updater = Path("/tmp/updater")
        image = updater / "c6-updater.img"
        run("tools/firmware/build_c6_updater.py", "--build-dir", updater, "--output", image)
        args.extend(["--factory-updater", image])
        archive(updater, image.name, "slave-build/xiaotai_c6_cp.bin")
        for name in ("slave-build", "host-build"):
            for suffix in ("elf", "map"):
                for path in (updater / name).glob("*." + suffix):
                    archive(updater, path.relative_to(updater))
    run(*args)
    build = WORK / "build"
    archive(build, "xiaotai_app.elf", "xiaotai_app.map", "flasher_args.json",
            "bootloader/bootloader.elf", "bootloader/bootloader.map", "bootloader/bootloader.bin")
    if row["artifact_mode"] == "app_irisfw":
        app, package = row["assets"]
        manifest = irisfw_package.build(build, WORK / "project", output=PUBLIC / package, release=version)
        if manifest["application"]["offset"] != 0x210000:
            raise ValueError("unexpected Mosaico application offset")
        flash = json.loads((build / "flasher_args.json").read_text(encoding="utf-8"))
        shutil.copyfile(build / flash["app"]["file"], PUBLIC / app)
    else:
        archive(build, "xiaotai_build_receipt.json")
        merge(build, PUBLIC / row["assets"][0])


def beken(row, board, receipt):
    subprocess.run(["sha256sum", "-c", "/opt/inputs/patches.sha256"],
                   cwd=ROOT / "platforms/beken/tools", check=True)
    data = tirtc_sources.load()
    entry = tirtc_sources.find_vendored(data, row["target"])
    rtc = ROOT / entry["origin_path"]
    shutil.copyfile("/opt/tirtc/libTiRTC.a", rtc / "lib/libTiRTC.a")
    tirtc_sources.verify_vendored(entry, rtc, root=ROOT)
    out = board_registry.beken_build_dir(ROOT, board, row["variant"]) / "out"
    if out.exists():
        raise ValueError("refusing stale Beken build")
    run("tools/build.py", "--board", board.id, "--variant", row["variant"], "--release")
    signature = (out / ".xiaotai_build_sig").read_text(encoding="utf-8").strip()
    identity = dict(receipt, build_profile="release", build_sig=signature,
                    all_app_sha256=digest(out / "all-app.bin"), ota_sha256=digest(out / "app_pack.rbl"))
    (out / "build_identity.json").write_text(json.dumps(identity, indent=2), encoding="utf-8")
    run("tools/package_validation_firmware.py", "--board", board.id, "--variant", row["variant"],
        "--beken-build-profile", "release", "--output", WORK)
    archive(out, "ap.elf", "cp.elf", "ap.map", "cp.map", "build_identity.json")
    shutil.copyfile(out / "all-app.bin", PUBLIC / row["assets"][0])


def rv1106(row):
    run("tools/build_rv1106.py")
    features, = (ROOT / "build").glob(row["board_id"] + "-*/features.json")
    build = features.parent
    archive(build, "features.json")
    for name in ("luckfox-tirtc", "tirtc-supervisor"):
        shutil.copyfile(build / name, SYMBOLS / (name + ".elf"))
    for path in build.glob("*.so"):
        archive(build, path.name)
    shutil.copyfile("port/linux/rv1106/dist/xiaotai-ultra-w.zip", PUBLIC / row["assets"][0])


def main():
    os.chdir(ROOT)
    row = json.loads(os.environ["ROW"])
    version = os.environ["VERSION"]
    boards = board_registry.load_boards(ROOT)
    plan = release_plan(boards, version)
    if row not in plan["matrix"][row["platform"]]["include"]:
        raise ValueError("matrix does not match checkout")
    source = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True, encoding="utf-8").strip()
    (ROOT / "VERSION").write_text(version + "\n", encoding="utf-8")
    _, number = read_repo_version(ROOT)
    receipt = dict(row, version=version, build_number=number, source_commit=source,
                   builder=os.environ["IMAGE"])
    PUBLIC.mkdir()
    SYMBOLS.mkdir()
    flags = f"-ffile-prefix-map={ROOT}=. -fmacro-prefix-map={ROOT}=."
    os.environ.update(EXTRA_CPPFLAGS=flags, CFLAGS=flags, CXXFLAGS=flags)
    if row["platform"] == "esp_idf":
        esp(row, version)
    elif row["platform"] == "beken":
        beken(row, next(b for b in boards if b.id == row["board_id"]), receipt)
    elif row["platform"] == "rv1106":
        rv1106(row)
    if sorted(p.name for p in PUBLIC.iterdir()) != sorted(row["assets"]):
        raise ValueError("wrong public build inventory")
    receipt["sha256"] = {p.name: digest(p) for p in PUBLIC.iterdir()}
    (SYMBOLS / "release-receipt.json").write_text(json.dumps(receipt, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
