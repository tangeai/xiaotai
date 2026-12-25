#!/usr/bin/env python3
"""Create a local board release; never modifies the SDK or publishes binaries."""
import argparse
import hashlib
import gzip
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT.parents[2]
UI = PROJECT / "app/status_panel/companion"
LVGL = Path(os.environ.get("XT_LVGL_DIR", ROOT / ".deps/lvgl"))
SDK = Path(os.environ.get("SDK_ROOT", ROOT.parent / "luckfox-pico")).resolve()
DEPS_ROOT = Path(os.environ.get("DEPS_ROOT", ROOT / ".deps/media"))
DEPS = Path(os.environ.get("DEPS", DEPS_ROOT / "install"))
SYSROOT = SDK / "sysdrv/source/buildroot/buildroot-2023.02.6/output/host/arm-buildroot-linux-uclibcgnueabihf/sysroot"
MEDIA = Path(os.environ.get("XT_MEDIA_DIR", SDK / "output/out/media_out"))
RGA = Path(os.environ.get("XT_RGA_DIR", SDK / "media/rga/out"))
TOOLS = SDK / "tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin"
READELF = TOOLS / "arm-rockchip830-linux-uclibcgnueabihf-readelf"
STRIP = TOOLS / "arm-rockchip830-linux-uclibcgnueabihf-strip"
PATCHELF = shutil.which("patchelf")
BASE = {"libc.so.0", "libm.so.0", "libpthread.so.0", "libdl.so.0", "librt.so.0", "libutil.so.0", "libresolv.so.0", "ld-uClibc.so.0", "ld-uClibc.so.1"}


def needed(path):
    text = subprocess.check_output([str(READELF), "-d", str(path)], text=True)
    return re.findall(r"\(NEEDED\).*?\[(.*?)\]", text)


def sha(path):
    with path.open("rb") as stream:
        digest = hashlib.sha256()
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
        return digest.hexdigest()


def write_board_archive(release, plain, epoch=None):
    # The board installer verifies root ownership. Source builds can run as a
    # normal user; the numeric owners below take effect only on board extraction.
    def board_owner(info):
        info.uid = info.gid = 0
        info.uname = info.gname = "root"
        if epoch is not None:
            info.mtime = epoch
        return info

    with tarfile.open(plain, "w") as out:
        out.add(release, arcname=release.name, filter=board_owner)


def copy_trust(source, destination, pins):
    # Read once and stage only the bytes checked. An explicitly supplied
    # directory is read-only, and is never populated or repaired implicitly.
    verified = {}
    for name, expected in pins.items():
        path = source / name
        if path.is_symlink() or not path.is_file() or path.stat().st_size > 2_000_000:
            raise ValueError(f"Missing or invalid trust input: {name}")
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != expected:
            raise ValueError(f"Unexpected trust input: {name}")
        verified[name] = data
    destination.mkdir()
    for name, payload in verified.items():
        (destination / name).write_bytes(payload)


def stage_trust(destination):
    records = ROOT / "config/trust"
    metadata = json.loads((records / "provenance.json").read_text(encoding="utf-8"))
    pins = {"cacert.pem": metadata["sha256"], "MPL-2.0.txt": metadata["license_sha256"]}
    custom = os.environ.get("XT_TRUST_DIR")
    source = Path(custom) if custom else ROOT / ".deps/trust"
    if not custom and not source.exists():
        source.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=source.parent) as tmp:
            for name, url in (("cacert.pem", metadata["source"]),
                              ("MPL-2.0.txt", metadata["license_url"])):
                subprocess.run(["curl", "--fail", "--silent", "--show-error", "--location",
                                "--proto", "=https", "--proto-redir", "=https", "--retry", "2",
                                "--max-time", "45", "--max-filesize", "2000000",
                                "--output", str(Path(tmp) / name), url], check=True)
            copy_trust(Path(tmp), Path(tmp) / "checked", pins)
            (Path(tmp) / "checked").rename(source)
    copy_trust(source, destination, pins)
    for name in ("provenance.json", "cacert.pem.sha256"):
        shutil.copy2(records / name, destination / name)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--release", required=True)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--dist", type=Path, default=ROOT / "dist")
    args = parser.parse_args()
    if not PATCHELF:
        parser.error("Install patchelf on the build host to make every bundled DSO self-contained")
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", args.release):
        parser.error("Invalid release")
    dist = args.dist.resolve()
    dist.mkdir(exist_ok=True)
    if any(os.path.lexists(dist / (args.release + suffix)) for suffix in ("", ".tar", ".tar.gz")):
        parser.error("Release already exists; choose a new release name")
    with tempfile.TemporaryDirectory(prefix=".package-", dir=dist) as work_dir:
        work = Path(work_dir)
        build_package(args, work)
        # Validate the board archive, then prove the transport archive contains
        # the same byte stream before making either file visible in dist.
        subprocess.run([sys.executable, str(ROOT / "tools/verify_package.py"),
                        str(work / (args.release + ".tar")), "--readelf", str(READELF)],
                       stdout=subprocess.DEVNULL, check=True)
        digest = hashlib.sha256()
        with gzip.open(work / (args.release + ".tar.gz"), "rb") as source:
            for block in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(block)
        if digest.hexdigest() != sha(work / (args.release + ".tar")):
            raise ValueError("compressed archive differs from the board archive")
        archive, plain = publish(work, dist, args.release)
    print(json.dumps({"archive": str(archive), "size": archive.stat().st_size, "sha256": sha(archive),
                      "board_tar": str(plain), "board_tar_sha256": sha(plain)}, indent=2))


def publish(work, dist, version):
    # Reserve the version after all validation/compression has succeeded.
    destination = dist / version
    destination.mkdir(mode=0o755)
    linked = []
    try:
        for path in (work / version).iterdir():
            path.rename(destination / path.name)
        for suffix in (".tar", ".tar.gz"):
            path = dist / (version + suffix)
            os.link(work / path.name, path)
            linked.append(path)
    except BaseException:
        for path in linked:
            path.unlink()
        shutil.rmtree(destination)
        raise
    return dist / (version + ".tar.gz"), dist / (version + ".tar")


def build_package(args, work):
    feature_data = (args.build_dir / "features.json").read_bytes()
    features = json.loads(feature_data)
    if features.get("app_version") != args.release:
        raise ValueError(f"Rebuild with --package {args.release} in the selected build directory")
    if features.get("board") != "luckfox-pico-ultra-w" or features.get("status") != "bring-up":
        raise ValueError("Expected an RV1106 bring-up build")
    for filename in ("luckfox-tirtc", "tirtc-supervisor", "libxt-peripherals.so"):
        if sha(args.build_dir / filename) != features["inputs"].get(filename):
            raise ValueError(f"{filename} does not match its build receipt")
    epoch = None
    if "SOURCE_DATE_EPOCH" in os.environ:
        value = os.environ["SOURCE_DATE_EPOCH"]
        if not re.fullmatch(r"[0-9]{1,10}", value) or int(value) > 0xffffffff:
            raise ValueError("SOURCE_DATE_EPOCH must be a Unix timestamp in gzip's 32-bit range")
        epoch = int(value)
    release = work / args.release
    release.mkdir()
    for name in ("bin", "lib", "config", "scripts", "licenses", "provenance"):
        (release / name).mkdir()
    records = []
    pending = []
    for name in ("luckfox-tirtc", "tirtc-supervisor"):
        source = args.build_dir.resolve() / name
        dest = release / "bin" / name
        shutil.copy2(source, dest)
        source_digest = sha(dest)
        if (source_digest != features["inputs"][name] or
                (name == "luckfox-tirtc" and source_digest != features.get("app_sha256"))):
            raise ValueError("Application binary does not match its build manifest; rebuild the application")
        subprocess.run([str(STRIP), "--strip-unneeded", str(dest)], check=True)
        dest.chmod(0o755)
        pending.append(dest)
        records.append({"file": str(dest.relative_to(release)), "source_sha256": source_digest, "sha256": sha(dest)})
    (release / "bin/tirtcctl").symlink_to("luckfox-tirtc")
    search = [DEPS / "lib", SYSROOT / "usr/lib", SYSROOT / "lib", MEDIA / "lib", RGA / "lib"]
    collected = set()
    provided = set()
    # Rockit loads the selected Skv/AEC implementation dynamically; it is not
    # represented by DT_NEEDED. Its own dependencies enter the same closure.
    runtime_roots = ["libxt-peripherals.so", "libaec_bf_process.so", "librkaudio_detect.so"]
    for soname in runtime_roots:
        source = (args.build_dir if soname == "libxt-peripherals.so" else MEDIA / "lib") / soname
        if not source.is_file():
            raise RuntimeError(f"Missing enabled runtime plugin: {soname}")
        dest = release / "lib" / soname
        shutil.copy2(source.resolve(), dest)
        if soname == "libxt-peripherals.so" and sha(dest) != features["inputs"][soname]:
            raise ValueError("peripheral module changed while packaging")
        subprocess.run([str(STRIP), "--strip-unneeded", str(dest)], check=True)
        subprocess.run([PATCHELF, "--force-rpath", "--set-rpath", "$ORIGIN", str(dest)], check=True)
        records.append({"file": str(dest.relative_to(release)), "source": source.name,
                        "source_sha256": sha(source), "sha256": sha(dest), "runtime_plugin": True})
        pending.append(dest)
        collected.add(soname)
    while pending:
        binary = pending.pop()
        for soname in needed(binary):
            if not re.fullmatch(r"lib[A-Za-z0-9_+.-]+\.so(?:\.[0-9]+)*|ld-uClibc\.so\.[01]", soname):
                raise ValueError("invalid DT_NEEDED name")
            if soname in BASE:
                provided.add(soname)
                continue
            if soname in collected:
                continue
            source = next((folder / soname for folder in search if (folder / soname).is_file()), None)
            if source is None:
                raise RuntimeError(f"Unresolved {soname}, required by {binary.name}")
            header = subprocess.check_output([str(READELF), "-h", str(source)], text=True)
            if not re.search(r"Machine:\s+ARM\s*$", header, re.M):
                raise RuntimeError(f"Non-ARM library {source}")
            dest = release / "lib" / soname
            shutil.copy2(source.resolve(), dest)
            subprocess.run([str(STRIP), "--strip-unneeded", str(dest)], check=True)
            # uClibc does not propagate the executable's RPATH to every indirect
            # dependency. Each private DSO must resolve its siblings itself.
            subprocess.run([PATCHELF, "--force-rpath", "--set-rpath", "$ORIGIN", str(dest)], check=True)
            records.append({"file": str(dest.relative_to(release)), "source": source.name, "source_sha256": sha(source), "sha256": sha(dest)})
            pending.append(dest)
            collected.add(soname)
    if features["rga"] and "librga.so" not in collected:
        raise RuntimeError("RGA enabled but the library is missing")
    # Rockit itself can bring in librga even when the CPU scaler was selected.
    # Only an explicitly compiled RGA backend consumes the im2d header.
    if features["rga"]:
        header = RGA / "include/rga/im2d_version.h"
        (release / "provenance/rga-backend.json").write_text(json.dumps({
            "supported_profile": "RV1106 CMA BGRA 320x240 centre crop170x240 CW90 to720x512",
            "activation": "APP_VIDEO_RGA build flag; runtime selection is reported by rga_backend stats",
            "header": header.name, "header_sha256": sha(header),
            "runtime_library": "lib/librga.so", "cpu_fallback": True,
            "terms": "Rockchip SDK vendor binary; original terms retained; no application MIT grant implied"
        }, indent=2) + "\n", encoding="utf-8")
    stage_trust(release / "config/trust")
    shutil.copytree(ROOT / "config/udhcpc", release / "config/udhcpc")
    shutil.copy2(MEDIA / "share/vqefiles/config_aivqe.json", release / "config/config_aivqe.json")
    for name in ("S95luckfox-tirtc", "install-on-board.sh", "disable-factory-boot-sound.sh"):
        shutil.copy2(ROOT / "scripts" / name, release / "scripts" / name)
    for name in ("LICENSE", "THIRD_PARTY_NOTICES.md"):
        shutil.copy2(ROOT / name, release / "licenses" / name)
    for name in ("device-core-MIT.txt", "device-core-NOTICES.md"):
        shutil.copy2(ROOT / "third_party" / name, release / "licenses" / name)
    shutil.copy2(PROJECT / "LICENSE", release / "licenses/xiaotai-LICENSE")
    shutil.copy2(PROJECT / "net/rtc/sources.json", release / "provenance/rtc-sources.json")
    for name in ("firmware-baseline.json", "tirtc-rv1103-2.3.0.sha256"):
        shutil.copy2(ROOT / "third_party" / name, release / "provenance" / name)
    for name in ("ui-notices.md", "ui-notices-lierda-MIT.txt", "ui-notices-esp32-MIT.txt"):
        shutil.copy2(UI / "third_party" / name, release / "licenses" / name)
    shutil.copy2(LVGL / "LICENCE.txt", release / "licenses/LVGL-MIT.txt")
    shutil.copy2(ROOT / "third_party/lvgl-sources.json", release / "provenance/lvgl-source.json")
    shutil.copy2(UI / "third_party/xiaotai-face-MIT.txt", release / "licenses/xiaotai-face-MIT.txt")
    shutil.copy2(UI / "third_party/xiaotai-face-source.json", release / "provenance/xiaotai-face-source.json")
    font_dir = UI / "assets/fonts"
    for name in ("OFL-NotoSansSC.txt", "OFL-Montserrat-7.200.txt", "OFL-FontAwesome-5.9.0.txt"):
        shutil.copy2(font_dir / name, release / "licenses" / name)
    shutil.copy2(font_dir / "manifest.json", release / "provenance/ui-fonts.json")
    shutil.copy2(font_dir / "lvgl-built-in-fonts.json", release / "provenance/lvgl-built-in-fonts.json")
    for path in (DEPS_ROOT / "licenses").glob("*"):
        if path.is_file() and path.name.startswith(("libjpeg-", "opus-", "mosquitto-")):
            shutil.copy2(path, release / "licenses" / path.name)
    for name in ("opus-COPYING", "mosquitto-LICENSE.txt", "libjpeg-turbo-3.2.1-LICENSE.md"):
        if not (release / "licenses" / name).is_file():
            raise ValueError(f"Missing dependency notice: {name}")
    # package.py consumes the feature list from the same build as the executable.
    if features["wakeword"]:
        kws_runtime = Path(os.environ.get("KWS_RUNTIME", ROOT / ".deps/kws-runtime"))
        if sha(kws_runtime / "build-manifest.txt") != features.get("wake_runtime_sha256"):
            raise RuntimeError("Missing or changed wake-word runtime manifest")
        for path in (kws_runtime / "licenses").iterdir():
            if path.is_file():
                shutil.copy2(path, release / "licenses" / path.name)
        shutil.copy2(PROJECT / "core/media/sense/third_party/voicute-kws/LICENSE", release / "licenses/voicute-kws-MIT.txt")
        shutil.copy2(kws_runtime / "build-manifest.txt", release / "provenance/kws-runtime-build.txt")
    (release / "provenance/features.json").write_bytes(feature_data)
    (release / "licenses/RUNTIME.txt").write_text(
        "Local deployment for Luckfox Pico Ultra W.\n"
        "TiRTC and Rockchip vendor binaries retain their original terms; no MIT grant is implied.\n"
        "System libraries copied from the matching Buildroot SDK retain their upstream licenses.\n"
        "Required firmware: RV1106 ARMv7 hard-float uClibc1.0.31, MIS5001 drivers and IQ files.\n",
        encoding="utf-8")
    (release / "provenance/runtime-files.json").write_text(json.dumps({
        "release": args.release, "files": records, "provided_by_firmware": sorted(provided)
    }, indent=2) + "\n", encoding="utf-8")
    (release / "RELEASE").write_text(args.release + "\n", encoding="ascii")
    entries = []
    for path in sorted(release.rglob("*")):
        if path.is_file() and not path.is_symlink():
            entries.append(f"{sha(path)}  {path.relative_to(release).as_posix()}")
    (release / "SHA256SUMS").write_text("\n".join(entries) + "\n", encoding="ascii")
    # Windows/shared-folder inputs may arrive as 0666. Normalize the archive's
    # permissions instead of propagating writable executables or trust files.
    release.chmod(0o755)
    for path in release.rglob("*"):
        if path.is_symlink():
            continue
        if path.is_dir():
            path.chmod(0o755)
        else:
            path.chmod(0o755 if path.parent.name in ("bin", "scripts") else 0o644)
    plain = work / (args.release + ".tar")
    write_board_archive(release, plain, epoch)
    archive = work / (args.release + ".tar.gz")
    with plain.open("rb") as source, gzip.GzipFile(filename=archive, mode="wb", mtime=epoch) as target:
        shutil.copyfileobj(source, target)


if __name__ == "__main__":
    main()
