#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check, locate and verify the official TiRTC packages listed in net/rtc/sources.json.

The repository carries no TiRTC library. net/rtc/sources.json names each
package by its path on the TiRTC release site with its SHA-256; a build
downloads the archive into a folder git ignores and keeps it only when the
hash matches. A chip without a package on the release site is listed under
"missing" and is never built from a package of another origin.

    python3 tools/tirtc_sources.py check                  # manifest rules
    python3 tools/tirtc_sources.py url esp32s3-idf6.0     # download address
    python3 tools/tirtc_sources.py verify esp32s3-idf6.0 FILE.tgz
    python3 tools/tirtc_sources.py fetch esp32s3-idf6.0 --dest tirtc-sdk
    python3 tools/tirtc_sources.py find esp32s31 6.1      # package or gap of a chip
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "net/rtc/sources.json"
RELEASE_ROOT = "https://repo-sdk.tange-ai.com/repository/tirtc-sdks/releases"
PACKAGE_FIELDS = {"id", "version", "chip", "system", "toolchain", "idf_versions", "path", "sha256"}
MISSING_FIELDS = {"chip", "system", "reason"}
BINARY_SUFFIXES = {".a", ".so", ".lib", ".dll", ".dylib", ".tgz", ".zip", ".tar", ".gz"}


class SourceError(ValueError):
    pass


def load(path=MANIFEST):
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    validate(data)
    return data


def validate(data):
    if data.get("schema") != 1:
        raise SourceError("schema must be 1")
    if data.get("release") != RELEASE_ROOT:
        raise SourceError(f"release must be the TiRTC release site {RELEASE_ROOT}")
    if set(data) - {"schema", "release", "rule", "packages", "missing"}:
        raise SourceError(f"unknown fields: {sorted(set(data) - {'schema', 'release', 'rule', 'packages', 'missing'})}")
    ids = set()
    for entry in data.get("packages", []):
        if set(entry) != PACKAGE_FIELDS:
            raise SourceError(f"package fields must be {sorted(PACKAGE_FIELDS)}: {entry.get('id')}")
        if entry["id"] in ids:
            raise SourceError(f"duplicate package {entry['id']}")
        ids.add(entry["id"])
        if not re.fullmatch(r"[0-9a-f]{64}", entry["sha256"]):
            raise SourceError(f"{entry['id']}: sha256 must be 64 lowercase hex digits")
        if not re.fullmatch(r"[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)+", entry["path"]) or ".." in entry["path"]:
            raise SourceError(f"{entry['id']}: path must be a relative path on the release site")
        if not entry["idf_versions"] or not all(re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", v) for v in entry["idf_versions"]):
            raise SourceError(f"{entry['id']}: idf_versions must list x.y.z versions")
    for gap in data.get("missing", []):
        if set(gap) != MISSING_FIELDS:
            raise SourceError(f"missing entries need {sorted(MISSING_FIELDS)}")
        if any(e["chip"] == gap["chip"] and e["system"].startswith(gap["system"]) for e in data["packages"]):
            raise SourceError(f"{gap['chip']} is listed as missing and as a package")


def package(data, package_id):
    for entry in data["packages"]:
        if entry["id"] == package_id:
            return entry
    raise SourceError(f"no official TiRTC package {package_id}")


def url(data, entry):
    return f"{data['release']}/{entry['path']}/{entry['path'].rsplit('/', 1)[-1]}.tgz"


def find(data, chip, idf):
    """The official package for a chip and ESP-IDF version, or the recorded gap."""
    for entry in data["packages"]:
        if entry["chip"] == chip and any(v == idf or v.startswith(idf + ".") for v in entry["idf_versions"]):
            return entry, None
    for gap in data.get("missing", []):
        if gap["chip"] == chip and (gap["system"] == f"ESP-IDF {idf}" or idf.startswith(gap["system"][8:])):
            return None, gap
    return None, None


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def verify(entry, archive):
    actual = sha256(archive)
    if actual != entry["sha256"]:
        raise SourceError(f"{archive}: SHA-256 {actual} is not the official {entry['sha256']}")


def tracked_binaries(root=ROOT):
    """TiRTC binaries inside net/rtc/: there must be none."""
    base = root / "net/rtc"
    return sorted(p for p in base.rglob("*") if p.is_file() and p.suffix.lower() in BINARY_SUFFIXES)


def fetch(data, entry, dest):
    dest = Path(dest)
    dest.mkdir(parents=True, exist_ok=True)
    archive = dest / (entry["path"].rsplit("/", 1)[-1] + ".tgz")
    if not (archive.is_file() and sha256(archive) == entry["sha256"]):
        partial = archive.with_suffix(".part")
        request = urllib.request.Request(url(data, entry), headers={"User-Agent": "xiaotai-tirtc-sources"})
        with urllib.request.urlopen(request, timeout=120) as response, open(partial, "wb") as out:
            for block in iter(lambda: response.read(1 << 20), b""):
                out.write(block)
        try:
            verify(entry, partial)
        except SourceError:
            partial.unlink()
            raise
        partial.replace(archive)
    return archive


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--manifest", default=str(MANIFEST))
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("check")
    sub.add_parser("url").add_argument("package")
    v = sub.add_parser("verify"); v.add_argument("package"); v.add_argument("archive")
    f = sub.add_parser("fetch"); f.add_argument("package"); f.add_argument("--dest", default=str(ROOT / "tirtc-sdk"))
    n = sub.add_parser("find"); n.add_argument("chip"); n.add_argument("idf")
    args = parser.parse_args(argv)
    try:
        data = load(args.manifest)
        if args.command == "check":
            binaries = tracked_binaries()
            if binaries:
                raise SourceError("TiRTC binaries must not be in the repository: " + ", ".join(map(str, binaries)))
            print(f"OK: {len(data['packages'])} official TiRTC packages, {len(data.get('missing', []))} missing")
        elif args.command == "url":
            print(url(data, package(data, args.package)))
        elif args.command == "verify":
            verify(package(data, args.package), args.archive)
            print("OK: matches the official SHA-256")
        elif args.command == "fetch":
            print(fetch(data, package(data, args.package), args.dest))
        else:
            entry, gap = find(data, args.chip, args.idf)
            if entry:
                print(f"{entry['id']} {entry['version']} {url(data, entry)}")
            elif gap:
                print(f"MISSING: {gap['chip']} {gap['system']}: {gap['reason']}")
                return 2
            else:
                print(f"UNKNOWN: no official TiRTC package for {args.chip} ESP-IDF {args.idf}")
                return 2
    except (SourceError, OSError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
