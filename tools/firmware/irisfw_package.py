#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Package a finished ESP-Mosaico build as the board's System Update package
(app.irisfw), the file its Vibe Mode and the ESP-Mosaico tools install.

ESP-Mosaico keeps its own bootloader, settings and Vibe Mode in the first
2 MB; an application lives in main_app (app/ota_0 at 0x210000). The package,
format esp-iris-system-update/0.2 and unsigned, carries just two things: the
partition-table sector the board must end up with and the application image.
It is a ZIP archive: manifest.json first (canonical JSON: sorted keys, no
spaces, UTF-8; the target chip and flash size, the SHA-256 of the table
sector, one entry per component with its offset, size, SHA-256 and file),
then the components in file-name order, each deflated with the fixed time
1980-01-01 00:00 and mode 0644, so the same build gives the same bytes.

The build is checked first with tools/firmware/app_only_flash.py (the built
table equals the project's partitions.csv, the application lies above the
board's 2 MB and fits its slot). Standard library only.

    python tools/firmware/irisfw_package.py BUILD_DIR --project PROJECT_DIR
        [--output BUILD_DIR/app.irisfw] [--partition main_app]
        [--minimum-recovery-version 0.2.0] [--release TEXT]
    python tools/firmware/irisfw_package.py --read FILE.irisfw
"""
import argparse
import hashlib
import io
import json
from pathlib import Path
import re
import struct
import sys
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import app_only_flash  # noqa: E402

FORMAT = "esp-iris-system-update/0.2"
PARTITION_TABLE_OFFSET = 0x8000
SECTOR = 0x1000
APPLICATION_ALIGNMENT = 0x10000
MANIFEST = "manifest.json"
MANIFEST_LIMIT = 3072  # bytes the board reads for the manifest
TIMESTAMP = (1980, 1, 1, 0, 0, 0)
TABLE_FILE = "partition-table.bin"
APPLICATION_FILE = "ota_0.bin"
ENTRY = struct.Struct("<2sBBII16sI")
OTA_0 = 0x10
RELEASE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._+-]{0,63}")
VERSION = re.compile(r"[0-9]+\.[0-9]+\.[0-9]+")


class PackageError(ValueError):
    pass


def _sha256(data):
    return hashlib.sha256(data).hexdigest()


def application_partition(sector, label):
    """Offset and size of the app/ota_0 partition called label in a table sector."""
    for at in range(0, len(sector) - ENTRY.size + 1, ENTRY.size):
        magic, kind, subtype, offset, size, name, _ = ENTRY.unpack_from(sector, at)
        if magic != b"\xaa\x50":
            break
        if name.split(b"\0", 1)[0].decode("ascii", "replace") == label:
            if (kind, subtype) != (0, OTA_0):
                raise PackageError(f"partition {label} is not app/ota_0")
            return offset, size
    raise PackageError(f"the partition table has no partition {label}")


def application_version(application):
    """The version in the image's application description (PROJECT_VER)."""
    if len(application) < 0x20 + 48 or struct.unpack_from("<I", application, 0x20)[0] != 0xABCD5432:
        raise PackageError("the application has no application description")
    return application[0x20 + 16:0x20 + 48].split(b"\0", 1)[0].decode("utf-8")


def chip_id(application):
    if len(application) < 24 or application[0] != 0xE9:
        raise PackageError("the application is not an ESP image")
    return struct.unpack_from("<H", application, 12)[0]


def package(table, application, *, label, release, minimum_recovery_version, flash_size):
    """The package that installs application into partition label with table."""
    if not table or len(table) > SECTOR:
        raise PackageError("the partition table must fit its 4 KiB sector")
    if not RELEASE.fullmatch(release or ""):
        raise PackageError("the release is 1 to 64 letters, digits and ._+- (a letter or digit first)")
    if not VERSION.fullmatch(minimum_recovery_version or ""):
        raise PackageError("the minimum recovery version is a version such as 0.2.0")
    if flash_size <= 0 or flash_size % SECTOR:
        raise PackageError("the flash size is a whole number of 4 KiB sectors")
    sector = table.ljust(SECTOR, b"\xff")
    offset, size = application_partition(sector, label)
    if offset % APPLICATION_ALIGNMENT or not application or len(application) > size or offset + size > flash_size:
        raise PackageError(f"the application does not fit partition {label} at {offset:#x}")
    files = {TABLE_FILE: sector, APPLICATION_FILE: application}
    manifest = {
        "schema": FORMAT,
        "release": release,
        "minimum_recovery_version": minimum_recovery_version,
        "target": {"chip_id": chip_id(application), "flash_size": flash_size},
        "target_layout_sha256": _sha256(sector),
        "components": [
            {"id": 1, "kind": "partition_table", "target_offset": PARTITION_TABLE_OFFSET,
             "size": SECTOR, "sha256": _sha256(sector), "file": TABLE_FILE},
            {"id": 2, "kind": "application", "target_offset": offset,
             "size": len(application), "sha256": _sha256(application), "file": APPLICATION_FILE},
        ],
    }
    text = json.dumps(manifest, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode("utf-8")
    if len(text) > MANIFEST_LIMIT:
        raise PackageError("the manifest is larger than the board reads")
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for name, data in [(MANIFEST, text), *sorted(files.items())]:
            info = zipfile.ZipInfo(name, TIMESTAMP)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o100644 << 16
            archive.writestr(info, data)
    return out.getvalue()


def read(data):
    """The manifest of a package, after checking every member against it."""
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        names = archive.namelist()
        if not names or names[0] != MANIFEST or len(set(names)) != len(names):
            raise PackageError("manifest.json must come first, once")
        text = archive.read(MANIFEST)
        manifest = json.loads(text)
        canonical = json.dumps(manifest, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode("utf-8")
        if manifest.get("schema") != FORMAT or text != canonical or len(text) > MANIFEST_LIMIT:
            raise PackageError(f"not a canonical {FORMAT} manifest")
        components = manifest["components"]
        if names[1:] != sorted(item["file"] for item in components):
            raise PackageError("the members are not the manifest's components in file-name order")
        chip, flash = manifest["target"]["chip_id"], manifest["target"]["flash_size"]
        for item in components:
            body = archive.read(item["file"])
            if len(body) != item["size"] or _sha256(body) != item["sha256"]:
                raise PackageError(f"{item['file']} does not match the manifest")
            if item["target_offset"] + item["size"] > flash:
                raise PackageError(f"{item['file']} lies past the end of flash")
            if item["kind"] == "partition_table":
                if (item["target_offset"], item["size"]) != (PARTITION_TABLE_OFFSET, SECTOR) or \
                        item["sha256"] != manifest["target_layout_sha256"]:
                    raise PackageError("the partition table is not the whole sector at 0x8000")
            elif item["kind"] == "application":
                if item["target_offset"] % APPLICATION_ALIGNMENT or chip_id(body) != chip:
                    raise PackageError("the application is misaligned or built for another chip")
            else:
                raise PackageError(f"a {item['kind']} component is not something this package installs")
    return manifest


def build(folder, project, *, output=None, label="main_app", minimum_recovery_version="0.2.0", release=None):
    """Check the build in folder against project, write the package; what was written."""
    folder = Path(folder)
    try:
        checked = app_only_flash.plan(folder, project)
    except app_only_flash.PlanError as error:
        raise PackageError(str(error)) from error
    if checked["slot"] != label:
        raise PackageError(f"the build's application goes to {checked['slot']}, not {label}")
    args = json.loads((folder / "flasher_args.json").read_text(encoding="utf-8"))
    if int(args["partition-table"]["offset"], 16) != PARTITION_TABLE_OFFSET:
        raise PackageError("the partition table must be at 0x8000")
    table = (folder / args["partition-table"]["file"]).read_bytes()
    application = (folder / args["app"]["file"]).read_bytes()
    flash_size = app_only_flash.number(args["flash_settings"]["flash_size"].removesuffix("B"))
    data = package(table, application, label=label, release=release or application_version(application),
                   minimum_recovery_version=minimum_recovery_version, flash_size=flash_size)
    manifest = read(data)
    target = Path(output) if output else folder / "app.irisfw"
    target.write_bytes(data)
    return {"file": str(target), "bytes": len(data), "sha256": _sha256(data), "release": manifest["release"],
            "chip_id": manifest["target"]["chip_id"], "flash_size": flash_size, "partition": label,
            "application": {"offset": checked["offset"], "bytes": checked["app_size"], "slot_bytes": checked["size"]}}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("build", nargs="?", help="finished ESP-IDF build directory")
    parser.add_argument("--project", help="the ESP-IDF project (its partitions.csv)")
    parser.add_argument("--output", help="the package to write (default BUILD/app.irisfw)")
    parser.add_argument("--partition", default="main_app")
    parser.add_argument("--minimum-recovery-version", default="0.2.0")
    parser.add_argument("--release", help="release text (default: the image's version)")
    parser.add_argument("--read", metavar="FILE", help="check a package and print its manifest")
    args = parser.parse_args(argv)
    try:
        if args.read:
            print(json.dumps(read(Path(args.read).read_bytes()), indent=2, ensure_ascii=False))
            return 0
        if not args.build or not args.project:
            parser.error("BUILD and --project are required")
        result = build(args.build, args.project, output=args.output, label=args.partition,
                       minimum_recovery_version=args.minimum_recovery_version, release=args.release)
    except (PackageError, OSError, KeyError, zipfile.BadZipFile, json.JSONDecodeError) as error:
        print(f"irisfw: {error}", file=sys.stderr)
        return 1
    result["file"] = Path(result["file"]).name
    print(json.dumps(result, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
