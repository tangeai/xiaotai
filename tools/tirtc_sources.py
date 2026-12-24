#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check, locate and verify the TiRTC packages listed in net/rtc/sources.json.

The repository carries no TiRTC library. net/rtc/sources.json names each
package by its path on the TiRTC release site with its SHA-256, and each
archive the official ESP-IDF component repository publishes ("components")
by its file paths at one fixed commit, each with its SHA-256. A build
downloads them into a folder git ignores and keeps them only when the hashes
match. "development" registers publisher CI archives separately. These can
be checked by explicit ID, but never selected by ESP-IDF or fetched for a release.

    python3 tools/tirtc_sources.py check                  # manifest rules
    python3 tools/tirtc_sources.py url jl701n-nano-mini-ci  # development only
    python3 tools/tirtc_sources.py verify jl701n-nano-mini-ci FILE.tgz
    python3 tools/tirtc_sources.py url esp32s3-idf6.0     # download address
    python3 tools/tirtc_sources.py verify esp32s3-idf6.0 FILE.tgz
    python3 tools/tirtc_sources.py fetch esp32s3-idf6.0 --dest tirtc-sdk
    python3 tools/tirtc_sources.py find esp32s31 6.1      # package or gap of a chip
    python3 tools/tirtc_sources.py fetch esp32p4-idf6.1   # component files into tirtc-sdk/esp32p4-idf6.1/
    python3 tools/tirtc_sources.py verify esp32p4-idf6.1 DIR  # a folder with the component files
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
import tarfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "net/rtc/sources.json"
RELEASE_ROOT = "https://repo-sdk.tange-ai.com/repository/tirtc-sdks/releases"
COMPONENT_ROOT = "https://github.com/tangeai/tirtc-esp-component"
COMPONENT_RAW = "https://raw.githubusercontent.com/tangeai/tirtc-esp-component"
CI_ROOT = "https://repo-sdk.tange-ai.com/repository/tirtc-sdks/ci/byle-jl701n-ace86s"
JL701N = {"id": "jl701n-nano-mini-ci", "version": "2.7.0", "chip": "jl701n", "system": "ucos2",
          "toolchain": "Clang 4.0.1", "abi": "pi32v2-r3", "variant": "mini"}
JL701N_MEMBERS = {"lib/libTiRTC.a", "include/tirtc/basedef.h", "include/tirtc/tiRTC.h",
                  "include/tirtc/tirtc_jl701n.h", "include/tirtc/tiRTC_stat.h", "include/tirtc/tgtrp.h"}
PACKAGE_FIELDS = {"id", "version", "chip", "system", "toolchain", "idf_versions", "path", "sha256"}
COMPONENT_FIELDS = {"id", "version", "chip", "system", "toolchain", "idf_versions", "commit", "contract", "package",
                    "package_sha256", "abi", "libc", "files"}
ABI_FIELDS = {"static_semaphore", "static_task", "tick", "time", "semaphore_alignment", "freertos_hz"}
TOP_FIELDS = {"schema", "release", "component", "rule", "packages", "components", "development", "missing"}
SHA_RE = re.compile(r"[0-9a-f]{64}")
PATH_RE = re.compile(r"[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)+")
MISSING_FIELDS = {"chip", "system", "reason"}
BINARY_SUFFIXES = {".a", ".so", ".lib", ".dll", ".dylib", ".tgz", ".zip", ".tar", ".gz"}


class SourceError(ValueError):
    pass


def load(path=MANIFEST):
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    validate(data)
    return data


def validate_development(entry):
    """Restrict the development channel to the reviewed JL701N CI package format."""
    fields = JL701N.keys() | {"sdk_commit", "commit", "build", "url", "sha256", "members"}
    if not isinstance(entry, dict) or entry.keys() != fields:
        raise SourceError(f"development fields must be {sorted(fields)}")
    if any(entry[key] != value for key, value in JL701N.items()):
        raise SourceError("development package must match the JL701N Nano mini contract")
    for key in ("commit", "sdk_commit"):
        if not isinstance(entry[key], str) or not re.fullmatch(r"[0-9a-f]{40}", entry[key]):
            raise SourceError(f"development {key} must be a full 40-digit commit")
    build = entry["build"]
    if not isinstance(build, str) or not re.fullmatch(entry["commit"][:7] + r"__[0-9]{8}-[0-9]{6}", build):
        raise SourceError("development build must match the TiRTC commit and timestamp")
    stem = f"tirtc__byle-jl701n-ace86s__byle-pi32v2-r3__{build}__mini"
    if entry["url"] != f"{CI_ROOT}/{stem}/{stem}.tgz":
        raise SourceError("development URL must match the publisher's JL701N CI build")
    members = entry["members"]
    if not isinstance(members, dict) or members.keys() != JL701N_MEMBERS:
        raise SourceError("development package must pin the library and all JL701N headers")
    for digest in (entry["sha256"], *members.values()):
        if not isinstance(digest, str) or not SHA_RE.fullmatch(digest):
            raise SourceError("development sha256 must be 64 lowercase hex digits")


def validate(data):
    if data.get("schema") != 1:
        raise SourceError("schema must be 1")
    if data.get("release") != RELEASE_ROOT:
        raise SourceError(f"release must be the TiRTC release site {RELEASE_ROOT}")
    if set(data) - TOP_FIELDS:
        raise SourceError(f"unknown fields: {sorted(set(data) - TOP_FIELDS)}")
    if data.get("components") and data.get("component") != COMPONENT_ROOT:
        raise SourceError(f"component must be the official component repository {COMPONENT_ROOT}")
    ids = set()
    for entry in data.get("packages", []):
        if set(entry) != PACKAGE_FIELDS:
            raise SourceError(f"package fields must be {sorted(PACKAGE_FIELDS)}: {entry.get('id')}")
        if entry["id"] in ids:
            raise SourceError(f"duplicate package {entry['id']}")
        ids.add(entry["id"])
        if not SHA_RE.fullmatch(entry["sha256"]):
            raise SourceError(f"{entry['id']}: sha256 must be 64 lowercase hex digits")
        if not PATH_RE.fullmatch(entry["path"]) or ".." in entry["path"]:
            raise SourceError(f"{entry['id']}: path must be a relative path on the release site")
        if not entry["idf_versions"] or not all(re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", v) for v in entry["idf_versions"]):
            raise SourceError(f"{entry['id']}: idf_versions must list x.y.z versions")
    for entry in data.get("components", []):
        if set(entry) != COMPONENT_FIELDS:
            raise SourceError(f"component fields must be {sorted(COMPONENT_FIELDS)}: {entry.get('id')}")
        if entry["id"] in ids:
            raise SourceError(f"duplicate package {entry['id']}")
        ids.add(entry["id"])
        if not re.fullmatch(r"[0-9a-f]{40}", entry["commit"]):
            raise SourceError(f"{entry['id']}: commit must be a full 40-digit commit of the component repository")
        if not SHA_RE.fullmatch(entry["package_sha256"]):
            raise SourceError(f"{entry['id']}: package_sha256 must be 64 lowercase hex digits")
        if set(entry["abi"]) != ABI_FIELDS or not all(isinstance(v, int) and v > 0 for v in entry["abi"].values()):
            raise SourceError(f"{entry['id']}: abi must give {sorted(ABI_FIELDS)} as positive sizes")
        if entry["libc"] not in ("newlib", "picolibc"):
            raise SourceError(f"{entry['id']}: libc must be newlib or picolibc")
        if "lib/libTiRTC.a" not in entry["files"] or "include/tirtc/tiRTC.h" not in entry["files"]:
            raise SourceError(f"{entry['id']}: files must hold lib/libTiRTC.a and include/tirtc/tiRTC.h")
        for dest, item in entry["files"].items():
            if set(item) != {"path", "sha256"} or not SHA_RE.fullmatch(item["sha256"]):
                raise SourceError(f"{entry['id']}: {dest} needs path and a 64-digit sha256")
            for path in (dest, item["path"], entry["contract"]):
                if not PATH_RE.fullmatch(path) or ".." in path:
                    raise SourceError(f"{entry['id']}: {path} must be a relative path")
        if not entry["idf_versions"] or not all(re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", v) for v in entry["idf_versions"]):
            raise SourceError(f"{entry['id']}: idf_versions must list x.y.z versions")
    development = data.get("development", [])
    if not isinstance(development, list):
        raise SourceError("development must be a list")
    for entry in development:
        validate_development(entry)
        if entry["id"] in ids:
            raise SourceError(f"duplicate package {entry['id']}")
        ids.add(entry["id"])
    for gap in data.get("missing", []):
        if set(gap) != MISSING_FIELDS:
            raise SourceError(f"missing entries need {sorted(MISSING_FIELDS)}")
        if any(e["chip"] == gap["chip"] and e["system"].startswith(gap["system"]) for e in entries(data)):
            raise SourceError(f"{gap['chip']} is listed as missing and as a package")


def entries(data):
    """Release entries only. Development builds must be requested by explicit ID."""
    return list(data.get("packages", [])) + list(data.get("components", []))


def is_development(entry):
    return "members" in entry


def is_component(entry):
    return "files" in entry


def package(data, package_id):
    for entry in entries(data) + data.get("development", []):
        if entry["id"] == package_id:
            return entry
    raise SourceError(f"no official TiRTC package {package_id}")


def url(data, entry):
    if is_development(entry):
        return entry["url"]
    if is_component(entry):
        return f"{data['component']}/tree/{entry['commit']}/{entry['contract']}"
    return f"{data['release']}/{entry['path']}/{entry['path'].rsplit('/', 1)[-1]}.tgz"


def file_url(entry, item):
    return f"{COMPONENT_RAW}/{entry['commit']}/{item['path']}"


def find(data, chip, idf):
    """The official package for a chip and ESP-IDF version, or the recorded gap."""
    for entry in entries(data):
        if entry["chip"] == chip and any(v == idf or v.startswith(idf + ".") for v in entry["idf_versions"]):
            return entry, None
    for gap in data.get("missing", []):
        if gap["chip"] == chip and (gap["system"] == f"ESP-IDF {idf}" or idf.startswith(gap["system"][8:])):
            return None, gap
    return None, None


def stream_sha256(stream):
    digest = hashlib.sha256()
    for block in iter(lambda: stream.read(1 << 20), b""):
        digest.update(block)
    return digest.hexdigest()


def sha256(path):
    with open(path, "rb") as stream:
        return stream_sha256(stream)


def verify_build_info(entry, content):
    if len(content) > 16384:
        raise SourceError("oversized build-info.env")
    contract = {}
    for line in content.decode("utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        key, sep, value = line.partition("=")
        if not sep or key in contract:
            raise SourceError("invalid build-info.env")
        contract[key] = value
    compiler, version = entry["toolchain"].split()
    required = {"SDK_NAME": "TiRTC-Nano", "SDK_VERSION": entry["build"], "TARGET": "byle-jl701n-ace86s",
                "VARIANT": entry["variant"], "ABI": entry["abi"], "TARGET_OS": entry["system"],
                "BUILD_TOOLCHAIN": compiler, "BUILD_TOOLCHAIN_VERSION": version,
                "BUILD_PLATFORM_SDK": "Byle-JL701N", "BUILD_PLATFORM_SDK_VERSION": entry["sdk_commit"][:8]}
    for key, value in required.items():
        if contract.get(key) != value:
            raise SourceError(f"build-info.env: missing or incompatible {key}")


def verify_development(entry, archive):
    """Read pinned members in place. Never extract the SDK or execute build-info.env."""
    prefix = entry["url"].split("/")[-2]
    expected = {f"{prefix}/{name}": digest for name, digest in entry["members"].items()}
    info = f"{prefix}/manifest/build-info.env"
    seen = set()
    try:
        with tarfile.open(fileobj=archive, mode="r:gz") as bundle:
            for member in bundle:
                name = member.name
                parts = name.split("/")
                if (parts[0] != prefix or any(part in ("", ".", "..") for part in parts)
                        or "\\" in name or name in seen or not (member.isfile() or member.isdir())):
                    raise SourceError(f"unexpected or duplicate CI archive member: {name}")
                seen.add(name)
                if name not in expected and name != info:
                    continue
                if not member.isfile():
                    raise SourceError(f"{name}: expected a regular file")
                with bundle.extractfile(member) as stream:
                    if name == info:
                        verify_build_info(entry, stream.read(16385))
                    elif stream_sha256(stream) != expected[name]:
                        raise SourceError(f"{name}: development SHA-256 mismatch")
    except (tarfile.TarError, EOFError, UnicodeError) as error:
        raise SourceError(f"invalid CI archive: {error}") from error
    missing = (expected.keys() | {info}) - seen
    if missing:
        raise SourceError(f"missing CI archive members: {sorted(missing)}")


def verify(entry, archive):
    if is_component(entry):
        for dest, item in entry["files"].items():
            path = Path(archive) / dest
            if not path.is_file():
                raise SourceError(f"{path}: missing")
            actual = sha256(path)
            if actual != item["sha256"]:
                raise SourceError(f"{path}: SHA-256 {actual} is not the official {item['sha256']}")
        return
    if is_development(entry):
        with open(archive, "rb") as stream:
            if stream_sha256(stream) != entry["sha256"]:
                raise SourceError(f"{archive}: development archive SHA-256 mismatch")
            stream.seek(0)
            verify_development(entry, stream)
        return
    actual = sha256(archive)
    if actual != entry["sha256"]:
        raise SourceError(f"{archive}: SHA-256 {actual} is not the official {entry['sha256']}")


def tracked_binaries(root=ROOT):
    """TiRTC binaries inside net/rtc/: there must be none."""
    base = root / "net/rtc"
    return sorted(p for p in base.rglob("*") if p.is_file() and p.suffix.lower() in BINARY_SUFFIXES)


def download(address, target, expected):
    target.parent.mkdir(parents=True, exist_ok=True)
    if target.is_file() and sha256(target) == expected:
        return
    partial = target.with_name(target.name + ".part")
    request = urllib.request.Request(address, headers={"User-Agent": "xiaotai-tirtc-sources"})
    with urllib.request.urlopen(request, timeout=120) as response, open(partial, "wb") as out:
        for block in iter(lambda: response.read(1 << 20), b""):
            out.write(block)
    actual = sha256(partial)
    if actual != expected:
        partial.unlink()
        raise SourceError(f"{address}: SHA-256 {actual} is not the official {expected}")
    partial.replace(target)


def fetch(data, entry, dest):
    if is_development(entry):
        raise SourceError("development only: use url and verify explicitly, not release fetch")
    if is_component(entry):
        folder = Path(dest) / entry["id"]
        for name, item in entry["files"].items():
            download(file_url(entry, item), folder / name, item["sha256"])
        verify(entry, folder)
        return folder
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
            print(f"OK: {len(data['packages'])} official TiRTC packages, {len(data.get('components', []))} from the "
                  f"official component, {len(data.get('missing', []))} missing"
                  + (f", {len(data['development'])} development only" if data.get("development") else ""))
        elif args.command == "url":
            print(url(data, package(data, args.package)))
        elif args.command == "verify":
            entry = package(data, args.package)
            verify(entry, args.archive)
            print("OK: development only, archive and member SHA-256 verified"
                  if is_development(entry) else "OK: matches the official SHA-256")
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
