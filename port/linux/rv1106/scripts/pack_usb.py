#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Prepare an application-only USB installer for the factory Ultra W 250607 image."""
import argparse
import hashlib
import io
import json
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile
import zipfile

HERE = Path(__file__).resolve().parent
CONFIG = HERE.parent / "config"
CURL = "build/libcurl-8.4.0/COPYING"
CURL_NOTICE = "b1d7feb949ea5023552029fbe0bf5db4f23c2f85e9b8e51e18536f0ecbf9c524"
CURL_LIB = "6b971dc0d397921d56d730735b11211b13a5733df1a59b657a402bc9e9890b56"
VQE = "1d160fde184935cf43a49feae7be0dfd24efdc82ff9de2ea8b35aba6318074f9"
VQE_URL = ("https://raw.githubusercontent.com/LuckfoxTECH/luckfox-pico/"
           "824b817f889c2cbff1d48fcdb18ab494a68f69d1/media/common_algorithm/"
           "common_algorithm/audio/rkaudio_algorithms/conf/config_aivqe.json")
SHIP = {"lib/libxt-peripherals.so", "lib/libjpeg.so.62", "lib/libopus.so.0",
        "lib/libmosquitto.so.1", "lib/libcurl.so.4"}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def system_libraries(stock):
    libs = {}
    for line in stock.decode("ascii").splitlines():
        digest, path = line.split("  ")
        if not re.fullmatch(r"[0-9a-f]{64}", digest):
            raise ValueError("invalid stock digest")
        if not re.fullmatch(r"/(?:oem/usr/|usr/)?lib/lib[\w+.-]+\.so(?:\.\d+)*", path):
            continue
        dest = "lib/" + Path(path).name
        if dest in libs or dest in SHIP:
            raise ValueError("conflicting system library: " + path)
        libs[dest] = path, digest
    return libs


def runtime_inventory(data, libs):
    # Keep the provenance of the binaries built here. Replace the SDK runtime
    # entries with the exact, unmodified files that will be copied on the board.
    receipt = json.loads(data)
    for entry in receipt["files"]:
        name = entry["file"]
        if name in libs:
            path, digest = libs[name]
            entry.update(source=path, source_sha256=digest, sha256=digest)
        elif name.startswith("lib/") and name not in SHIP:
            raise ValueError("unreviewed library: " + name)
        if name == "lib/libcurl.so.4" and entry["source_sha256"] != CURL_LIB:
            raise ValueError("unexpected libcurl build")
    return (json.dumps(receipt, indent=2) + "\n").encode()


def application(package, label, stock, notice, fetch):
    libs = system_libraries(stock)
    sums = {}
    result = io.BytesIO()
    with tarfile.open(package, "r:") as src, tarfile.open(fileobj=result, mode="w") as out:
        for item in src:
            path = item.name[len(label)+1:]
            item.mtime = 0
            item.pax_headers.clear()
            if not item.isfile():
                out.addfile(item)
                continue
            if path == "SHA256SUMS":
                continue
            if path in libs:
                sums[path] = libs[path][1]
                continue
            data = src.extractfile(item).read()
            if path in fetch:
                if sha(data) != fetch[path][1]:
                    raise ValueError("unexpected upstream input: " + path)
                sums[path] = sha(data)
                continue
            if path.startswith("lib/") and path not in SHIP:
                raise ValueError("unreviewed library: " + path)
            if path == "provenance/runtime-files.json":
                data = runtime_inventory(data, libs)
            sums[path] = sha(data)
            item.size = len(data)
            out.addfile(item, io.BytesIO(data))
        sums["licenses/curl-COPYING.txt"] = sha(notice)
        manifest = "".join(f"{sums[p]}  {p}\n" for p in sorted(sums)).encode()
        for name, data in (("licenses/curl-COPYING.txt", notice), ("SHA256SUMS", manifest)):
            item = tarfile.TarInfo(label + "/" + name)
            item.size = len(data)
            out.addfile(item, io.BytesIO(data))
    return result.getvalue()


def build(sdk, package, output):
    notice = (sdk / "sysdrv/source/buildroot/buildroot-2023.02.6/output" / CURL).read_bytes()
    if sha(notice) != CURL_NOTICE:
        raise ValueError("libcurl 8.4.0 notice mismatch")
    pins = json.loads((CONFIG / "trust/provenance.json").read_text(encoding="utf-8"))
    fetch = {"config/config_aivqe.json": (VQE_URL, VQE),
             "config/trust/cacert.pem": (pins["source"], pins["sha256"]),
             "config/trust/MPL-2.0.txt": (pins["license_url"], pins["license_sha256"])}
    stock = (CONFIG / "ultra-w-250607.sha256").read_bytes().replace(b"\r\n", b"\n")
    with tempfile.TemporaryDirectory() as tmp:
        archive = Path(tmp) / "bundle.tar"
        archive.write_bytes(package.read_bytes())
        check = HERE.parent / "tools/verify_package.py"
        info = json.loads(subprocess.check_output([sys.executable, check, archive]))
        if info["wake"] not in (None, "voice-r2", "disabled"):
            raise ValueError("external wake models are local only")
        payload = application(archive, info["release"], stock, notice, fetch)
    script = (HERE / "install-stock.sh").read_bytes()
    remote = {"app.tar": payload, "stock.sha256": stock, "install-stock.sh": script}
    urls = "".join(f"{digest}  {Path(path).name}  {url}\r\n"
                   for path, (url, digest) in fetch.items()).encode()
    files = {**remote, "sources.txt": urls}
    sums = "".join(f"{sha(data)}  {name}\n" for name, data in remote.items())
    sums += "".join(f"{digest}  {Path(path).name}\n" for path, (_, digest) in fetch.items())
    files["SHA256SUMS.txt"] = sums.encode()
    template = (HERE / "install.cmd").read_text(encoding="ascii")
    cmd = template.replace("@URL_SHA@", sha(urls)).replace("@SUM_SHA@", sha(sums.encode()))
    files["install.cmd"] = cmd.replace("\n", "\r\n").encode("ascii")
    for guide in ("flash.md", "flash.en.md"):
        files[guide] = (HERE.parents[3] / "boards/luckfox/pico-ultra-w" / guide).read_bytes()
    with zipfile.ZipFile(output, "x", compression=zipfile.ZIP_DEFLATED) as kit:
        for name, content in files.items():
            kit.writestr(zipfile.ZipInfo(name), content, compress_type=zipfile.ZIP_DEFLATED)
    print(sha(output.read_bytes()), output.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    try:
        build(args.sdk, args.package, args.output)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError, tarfile.TarError) as exc:
        parser.error(str(exc))
