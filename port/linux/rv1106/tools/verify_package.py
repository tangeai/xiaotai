#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check a local RV1106 application archive without running any target binary."""
import argparse
import hashlib
import json
import mmap
import os
from pathlib import Path, PurePosixPath
import re
import subprocess
import tarfile
import tempfile

BASE = {"libc.so.0", "libm.so.0", "libpthread.so.0", "libdl.so.0", "librt.so.0",
        "libutil.so.0", "libresolv.so.0", "ld-uClibc.so.0", "ld-uClibc.so.1"}
BINARIES = {"bin/luckfox-tirtc", "bin/tirtc-supervisor"}
PLUGINS = {"lib/libxt-peripherals.so", "lib/libaec_bf_process.so", "lib/librkaudio_detect.so"}
REQUIRED = BINARIES | PLUGINS | {
    "config/trust/MPL-2.0.txt", "config/trust/provenance.json", "config/trust/cacert.pem.sha256",
    "RELEASE", "SHA256SUMS", "config/trust/cacert.pem", "config/config_aivqe.json",
    "config/udhcpc/50-luckfox-network", "provenance/features.json", "provenance/runtime-files.json",
    "provenance/rtc-sources.json", "scripts/install-on-board.sh", "scripts/S95luckfox-tirtc",
    "licenses/xiaotai-LICENSE", "licenses/THIRD_PARTY_NOTICES.md",
}


def member(info, label):
    """Only root-owned regular files, directories and the local CLI alias."""
    path = PurePosixPath(info.name)
    if (not path.parts or path.parts[0] != label or path.as_posix() != info.name
            or ".." in path.parts or "\\" in info.name or any(ord(c) < 32 for c in info.name)
            or info.uid or info.gid):
        raise ValueError(f"unsafe archive member {info.name!r}")
    name = path.relative_to(label).as_posix()
    if info.issym():
        if name != "bin/tirtcctl" or info.linkname != "luckfox-tirtc":
            raise ValueError(f"unexpected symlink {name}")
    elif not (info.isdir() or info.isfile()) or info.mode & 0o7022:
        raise ValueError(f"unexpected type or unsafe mode for {name}")
    elif info.isdir() and info.mode != 0o755:
        raise ValueError(f"directory permissions for {name}")
    elif info.isfile():
        mode = 0o755 if name in BINARIES or name.startswith("scripts/") else 0o644
        if info.mode != mode:
            raise ValueError(f"file permissions for {name}")
    return name


def build_roots():
    # Pin checks to paths actually used by this build. Prebuilt OEM DSOs may
    # contain their vendor's own diagnostics; never patch their text in place.
    roots = [Path(__file__).resolve().parents[4], Path.home()]
    roots.extend(Path(os.environ[key]).resolve() for key in
                 ("SDK_ROOT", "TIRTC", "DEPS_ROOT", "DEPS", "XT_LVGL_DIR", "KWS_RUNTIME",
                  "KWS_INPUT", "KWS_WORK_ROOT", "RKNN_INCLUDE") if os.environ.get(key))
    return tuple(os.fsencode(str(path) + os.sep) for path in roots if len(path.parts) >= 3)


def check_origins(path, name, roots):
    if not path.stat().st_size:
        return
    built = (name in BINARIES or name == "lib/libxt-peripherals.so" or
             name.startswith(("lib/libopus.so", "lib/libmosquitto.so", "lib/libjpeg.so")))
    with path.open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        if re.search(rb"-----BEGIN (?:[A-Z0-9-]+ )*PRIVATE KEY-----", data):
            raise ValueError(f"private key material in {name}")
        if (any(data.find(prefix) >= 0 for prefix in roots) or
                (built and re.search(rb"(?:/(?:home|Users)/|[a-zA-Z]:[\\/]Users[\\/])[^\\/\x00]+[\\/]", data))):
            raise ValueError(f"local build path in {name}")


def elf(readelf, path, name):
    output = subprocess.check_output([readelf, "-W", "-h", "-l", "-d", path],
                                     env=dict(os.environ, LC_ALL="C"), text=True)
    if not (re.search(r"Machine:\s+ARM\s*$", output, re.M) and "ELF32" in output
            and "hard-float ABI" in output and "little endian" in output):
        raise ValueError(f"expected an ARM little-endian hard-float ELF in {name}")
    rpaths = re.findall(r"\((?:RPATH|RUNPATH)\).+?\[([^\]]+)\]", output)
    expected = "$ORIGIN/../lib" if name in BINARIES else "$ORIGIN"
    if rpaths != [expected]:
        raise ValueError(f"unexpected library search path for {name}: {rpaths}")
    if name in BINARIES and not re.search(r"interpreter: /lib/ld-uClibc\.so\.[01]\]", output):
        raise ValueError(f"wrong dynamic loader for {name}")
    return set(re.findall(r"\(NEEDED\).+?\[([^\]]+)\]", output))


def check_wake(features, files):
    runtime = "provenance/kws-runtime-build.txt"
    notices = {"licenses/" + name for name in (
        "tflite-micro-APACHE-2.0.txt", "flatbuffers-APACHE-2.0.txt", "voicute-kws-MIT.txt",
        "kissfft-COPYING.txt", "kissfft-BSD-3-Clause.txt", "printf-MIT.txt", "kws-runtime-sources.txt")}
    if features["wakeword"] is False:
        if (features.get("wake_profile") is not None or features.get("wake_runtime_sha256") is not None
                or runtime in files or notices.intersection(files)):
            raise ValueError("wake components present in a build with wake disabled")
        return
    selected = features.get("wake_profile")
    if features["wakeword"] is not True or not isinstance(selected, dict):
        raise ValueError("expected a wake model receipt")
    registry = Path(__file__).with_name("wake_profiles.json")
    allowed = json.loads(registry.read_text(encoding="utf-8"))
    if not any(selected == {"name": name, **profile} for name, profile in allowed.items()):
        raise ValueError("invalid wake model, classifier or output quantization")
    if (not notices.issubset(files) or runtime not in files
            or files[runtime] != features.get("wake_runtime_sha256")):
        raise ValueError("missing notice or inconsistent wake runtime receipt")


def verify(path, readelf="readelf"):
    names, files, raw, deps = set(), {}, {}, {}
    label = None
    roots = build_roots()
    with tempfile.TemporaryDirectory(prefix="xt-verify-") as scratch, tarfile.open(path, "r:*") as archive:
        for info in archive:
            if label is None:
                if not info.isdir() or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", info.name):
                    raise ValueError("expected a single release directory")
                label = info.name
            name = member(info, label)
            if name in names:
                raise ValueError(f"duplicate path {name}")
            names.add(name)
            if name == "bin/tirtcctl" and not info.issym():
                raise ValueError("the CLI must be the local application alias")
            if not info.isfile():
                continue
            if name.startswith("bin/") and name not in BINARIES:
                raise ValueError(f"unexpected binary {name}")
            if name.startswith("lib/") and not re.fullmatch(r"lib/lib[A-Za-z0-9_+.-]+\.so(?:\.[0-9]+)*", name):
                raise ValueError(f"unexpected library {name}")
            if name.endswith((".key", ".a", ".pem.key")) or PurePosixPath(name).name == "identity.json":
                raise ValueError(f"unexpected private file {name}")
            digest = hashlib.sha256()
            # A fixed scratch filename ensures an archive path cannot redirect writes.
            staged = Path(scratch) / "member"
            with archive.extractfile(info) as source, staged.open("wb") as dest:
                for block in iter(lambda: source.read(1024 * 1024), b""):
                    digest.update(block)
                    dest.write(block)
            check_origins(staged, name, roots)
            files[name] = digest.hexdigest()
            if name in BINARIES or name.startswith("lib/"):
                deps[name] = elf(readelf, staged, name)
            elif name in {"RELEASE", "SHA256SUMS", "provenance/features.json", "provenance/runtime-files.json"}:
                raw[name] = staged.read_text(encoding="utf-8")
    missing = (REQUIRED - files.keys()) | ({"bin/tirtcctl"} - names)
    if missing:
        raise ValueError(f"incomplete package: {sorted(missing)}")
    trust = Path(__file__).resolve().parents[1] / "config/trust"
    policy = json.loads((trust / "provenance.json").read_text(encoding="utf-8"))
    trusted = {"config/trust/cacert.pem": policy["sha256"],
               "config/trust/MPL-2.0.txt": policy["license_sha256"]}
    for item in ("provenance.json", "cacert.pem.sha256"):
        trusted["config/trust/" + item] = hashlib.sha256((trust / item).read_bytes()).hexdigest()
    for item, expected in trusted.items():
        if files.get(item) != expected:
            raise ValueError(f"unexpected trust material: {item}")
    checks = {}
    for line in raw["SHA256SUMS"].splitlines():
        pair = re.fullmatch(r"([0-9a-f]{64})  (.+)", line)
        if not pair or pair[2] in checks:
            raise ValueError("invalid or duplicated SHA256SUMS entry")
        checks[pair[2]] = pair[1]
    if checks != {k: v for k, v in files.items() if k != "SHA256SUMS"}:
        raise ValueError("unlisted file, missing payload or checksum mismatch")
    features = json.loads(raw["provenance/features.json"])
    closure = json.loads(raw["provenance/runtime-files.json"])
    if (raw["RELEASE"] != label + "\n" or features["app_version"] != label
            or features["board"] != "luckfox-pico-ultra-w" or features["status"] != "bring-up"
            or closure["release"] != label):
        raise ValueError("release label or target does not match its receipts")
    check_wake(features, files)
    recorded = {item["file"]: item for item in closure["files"]}
    if len(recorded) != len(closure["files"]) or set(recorded) != set(deps):
        raise ValueError("runtime inventory differs from the archive")
    for name, record in recorded.items():
        if record["sha256"] != files[name]:
            raise ValueError(f"runtime receipt mismatch for {name}")
    for name in BINARIES | {"lib/libxt-peripherals.so"}:
        if recorded[name]["source_sha256"] != features["inputs"][PurePosixPath(name).name]:
            raise ValueError(f"binary belongs to a different build: {name}")
    all_needed = set().union(*deps.values())
    supplied = {PurePosixPath(k).name for k in deps if k.startswith("lib/")}
    missing = all_needed - BASE - supplied
    if missing or set(closure["provided_by_firmware"]) != all_needed & BASE:
        raise ValueError(f"inconsistent runtime closure, unresolved dependencies {sorted(missing)}")
    if supplied & BASE or any(dep in deps["bin/luckfox-tirtc"] for dep in
                              ("librockit.so", "librkaiq.so", "libxt-peripherals.so")):
        raise ValueError("base libraries and hardware-only plugins must not load at CLI startup")
    return {"release": label, "checked_files": len(files), "libraries": len(supplied),
            "firmware_libraries": sorted(all_needed & BASE), "product": features["product"],
            "wake": (features.get("wake_profile") or {}).get("name"),
            "vision_rknn": features["vision_rknn"], "rga": features["rga"]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("--readelf", default="readelf")
    args = parser.parse_args()
    try:
        print(json.dumps(verify(args.archive, args.readelf), ensure_ascii=False))
    except (OSError, KeyError, ValueError, TypeError, tarfile.TarError, subprocess.CalledProcessError) as error:
        parser.error(str(error))
