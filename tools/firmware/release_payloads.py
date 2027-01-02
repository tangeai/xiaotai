# SPDX-License-Identifier: MIT
"""Offline checks for public ESP, BK7258 and RV1106 release payloads."""
from __future__ import annotations

import hashlib
import io
import operator
from functools import reduce
from pathlib import Path, PurePosixPath
import re
import stat
import struct
import tarfile
import tempfile
import zipfile

from . import app_only_flash, irisfw_package as iris, product_build
from .esp_image_identity import VALIDATION_CHIPS

AP_START = 0x165000
AP_LIMIT = 2_621_440
USER_PATH = re.compile(rb"(?<![\w./~-])/(?:users|home|root)/")
CHANNEL = rb"-(?:dev|dirty|rc|beta|alpha)"
VERSION_MARKER = re.compile(
    rb"(?<![0-9])[0-9]+\.[0-9]+\.[0-9]+" + CHANNEL + rb"(?:\.[0-9]+)*(?:" + CHANNEL + rb")?")


def has_user_path(data):
    normalized = data.lower().replace(b"\\", b"/")
    if not any(prefix in normalized for prefix in (b"/users/", b"/home/", b"/root/")):
        return False
    return USER_PATH.search(normalized) is not None


def model_version(data, match):
    # FlatBuffer strings carry a little-endian byte count and a trailing NUL.
    # The model producer's dated build label ends in -devYYYYMMDD.
    start, end = match.span()
    return (match[0].endswith(b"-dev") and start >= 4 and
            data[start - 4:start] == struct.pack("<I", end - start + 8) and
            re.fullmatch(rb"[0-9]{8}\0", data[end:end + 9]) is not None)


def scan(data, version, label):
    # Most public data is binary. Locate a channel before parsing version text.
    matches = VERSION_MARKER.finditer(data) if re.search(CHANNEL, data) else ()
    for match in matches:
        marker = match[0]
        if marker == version.encode() or model_version(data, match):
            continue
        # live_services.c stores a NUL-delimited fallback for an unknown build.
        if (marker == b"0.0.0-dev" and data[match.start() - 1:match.start()] == b"\0"
                and data[match.end():match.end() + 1] == b"\0"):
            continue
        raise ValueError(f"{label}: forbidden version {marker.decode()}")
    if has_user_path(data):
        raise ValueError(f"{label}: local user path")


def require_version(data, version, label):
    # Match a whole runtime version, never a prefix of a different build.
    if not re.search(rb"(?<![\w.+-])" + re.escape(version.encode()) + rb"(?![\w.+-])", data):
        raise ValueError(f"{label}: missing runtime version {version}")


def read_sums(data):
    entries = {}
    for number, line in enumerate(data.decode("utf-8").splitlines(), 1):
        match = re.fullmatch(r"([0-9a-f]{64})  (.+)", line)
        if not match or match[2] in entries:
            raise ValueError(f"malformed or duplicate SHA256SUMS entry on line {number}")
        entries[match[2]] = match[1]
    return entries


def partition_rows(board, sector):
    """Compare the actual sector with the same layout selection as IDF staging."""
    if len(sector) != iris.SECTOR:
        raise ValueError("truncated partition table")
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        table = folder / iris.TABLE_FILE
        table.write_bytes(sector)
        try:
            rows = app_only_flash.read_board_table(table)
        except app_only_flash.PlanError as exc:
            raise ValueError(f"partition table: {str(exc).removeprefix(str(table) + ': ')}") from exc
        single = board.manifest_path.with_name("sdkconfig.single-slot.defaults").is_file()
        if not product_build.write_declared_partitions(folder, board.data, s31_single_slot=single):
            folder = Path(__file__).resolve().parents[2] / "firmware/esp-idf/common/chips" / board.data["target"]
        if rows != app_only_flash.read_csv(folder / "partitions.csv"):
            raise ValueError("partition table differs from board layout")
        return rows


def esp_image(data, start, target, version=None):
    """Validate one unsigned image and return the first byte after its digest."""
    header = data[start:start + 24]
    if (iris.chip_id(header) != VALIDATION_CHIPS[target] or
            not 1 <= header[1] <= 16 or header[23] != 1):
        raise ValueError(f"invalid ESP header or chip at {start:#x}")
    pos, checksum = start + 24, 0xEF
    for index in range(header[1]):
        if pos + 8 > len(data):
            raise ValueError("truncated ESP segment header")
        size, = struct.unpack_from("<I", data, pos + 4)
        pos += 8
        if not size or size % 4 or pos + size > len(data):
            raise ValueError(f"invalid ESP segment size at {pos:#x}")
        if not index and version is not None:
            if size < 256 or iris.application_version(data[start:start + 288]) != version:
                raise ValueError(f"ESP application description version must be {version}")
        checksum = reduce(operator.xor, memoryview(data)[pos:pos + size], checksum)
        pos += size
    end = (pos // 16 + 1) * 16
    if end > len(data) or any(data[pos:end - 1]) or data[end - 1] != checksum:
        raise ValueError(f"ESP image checksum mismatch at {end - 1:#x}")
    if hashlib.sha256(memoryview(data)[start:end]).digest() != data[end:end + 32]:
        raise ValueError(f"ESP image SHA-256 mismatch at {end:#x}")
    return end + 32


def padding(data, start, end):
    if start > end or data.count(b"\xff", start, end) != end - start:
        raise ValueError(f"invalid erased padding in [{start:#x}, {end:#x})")


def merged(board, data, version):
    target = board.data["target"]
    boot = 0x2000 if target in ("esp32p4", "esp32s31") else 0
    padding(data, 0, boot)
    table = iris.PARTITION_TABLE_OFFSET
    padding(data, esp_image(data, boot, target), table)
    pos = table + iris.SECTOR
    rows = partition_rows(board, data[table:pos])
    apps = {sub: (off, size) for _, kind, sub, off, size in rows if kind == 0}
    # A factory image alongside ota_0 is the coprocessor updater, with its own version.
    if 0 in apps and iris.OTA_0 in apps:
        off, capacity = apps[0]
        padding(data, pos, off)
        pos = esp_image(data, off, target)
        if pos > off + capacity:
            raise ValueError("factory updater exceeds partition")
    off, capacity = apps[iris.OTA_0 if iris.OTA_0 in apps else 0]
    padding(data, pos, off)
    if len(data) > off + capacity or esp_image(data, off, target, version) != len(data):
        raise ValueError("ESP application exceeds partition or has a trailer")
    return f"ESP {target}, app {off:#x}, partition MD5, checksum, SHA-256"


def iris_pair(board, image, package, version):
    if esp_image(image, 0, board.data["target"], version) != len(image):
        raise ValueError("ESP application has a trailer")
    manifest = iris.read(package)
    with zipfile.ZipFile(io.BytesIO(package)) as archive:
        for name in archive.namelist():
            scan(archive.read(name), version, name)
        sector = archive.read(iris.TABLE_FILE)
        partition_rows(board, sector)
        offset, capacity = iris.application_partition(sector, "main_app")
        if archive.read(iris.APPLICATION_FILE) != image:
            raise ValueError("IrisFW main_app differs from standalone app")
    components = [(entry["kind"], entry["file"], entry["target_offset"]) for entry in manifest["components"]]
    if (components != [("partition_table", iris.TABLE_FILE, iris.PARTITION_TABLE_OFFSET),
                       ("application", iris.APPLICATION_FILE, offset)] or len(image) > capacity or
            manifest["target"]["flash_size"] != board.data["resources"]["flash_bytes"] or
            manifest["release"] != version):
        raise ValueError("invalid IrisFW main_app layout, capacity or release")
    return f"ESP IrisFW main_app {offset:#x}, partition MD5, checksum, SHA-256, byte match"


def crc_entry(byte):
    value = byte << 8
    for _ in range(8):
        value = ((value << 1) ^ (0x8005 if value & 0x8000 else 0)) & 0xFFFF
    return value


CRC_TABLE = tuple(map(crc_entry, range(256)))


def beken(data, version):
    # Both v3.0.0 vendor images end in an erased block rounded up to a
    # 32-byte file boundary. Only complete 34-byte records carry data.
    end = len(data) // 34 * 34
    erased = b"\xff" * 34
    while end and data[end - 34:end] == erased:
        end -= 34
    padded = (end + 34 + 31) // 32 * 32
    if len(data) not in (end, padded) or data[end:] != b"\xff" * (len(data) - end):
        raise ValueError("BK7258 invalid 34-byte block alignment or erased tail")
    ap_size = (end - AP_START) // 34 * 32
    if not 0 < ap_size <= AP_LIMIT:
        raise ValueError(f"BK7258 AP size {ap_size} outside 1..{AP_LIMIT}")
    payload = bytearray()
    count = 0
    for pos in range(0, end, 34):
        block = data[pos:pos + 34]
        payload.extend(block[:32])
        if block == erased:
            if pos in (0, 0x11000, AP_START):
                raise ValueError(f"missing BK7258 image at {pos:#x}")
            continue
        # Armino: polynomial 0x8005, initial 0xffff, MSB first, big-endian CRC.
        crc = 0xFFFF
        for byte in block[:32]:
            crc = (crc << 8 & 0xFFFF) ^ CRC_TABLE[(crc >> 8) ^ byte]
        if crc != int.from_bytes(block[32:], "big"):
            raise ValueError(f"BK7258 CRC16 mismatch at {pos:#x}")
        count += 1
    scan(payload, version, "BK7258 payload")
    require_version(payload[-ap_size:], version, "BK7258 AP")
    return f"BK7258 {count} CRC16 blocks, AP {ap_size} B (32-byte aligned)"


def arm_elf(data, name):
    if (len(data) < 52 or data[:6] != b"\x7fELF\x01\x01" or
            struct.unpack_from("<H", data, 18)[0] != 40 or
            struct.unpack_from("<I", data, 36)[0] & 0x600 != 0x400):
        raise ValueError(f"{name}: expected little-endian ARM ELF32 hard-float")


def member_path(name):
    path = PurePosixPath(name)
    if (not path.parts or path.is_absolute() or ".." in path.parts or path.as_posix() != name
            or "\\" in name or ":" in name or not name.isprintable()):
        raise ValueError(f"unsafe archive path {name!r}")
    return path


def check_tar(data, version):
    files, seen, directories = {}, set(), set()
    root = None
    count = 0
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:") as archive:
        for member in archive:
            path = member_path(member.name)
            if root is None:
                if not member.isdir() or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", member.name):
                    raise ValueError("unsafe app.tar release directory")
                root = path
            if path in seen:
                raise ValueError(f"duplicate app.tar member {path}")
            seen.add(path)
            # Every parent must already be a directory under the one release root.
            if path != root and path.parent not in directories:
                raise ValueError(f"unsafe app.tar parent for {path}")
            name = path.relative_to(root).as_posix()
            if name == "bin/tirtcctl":
                if not member.issym() or member.linkname != "luckfox-tirtc" or member.size:
                    raise ValueError(f"unsafe app.tar alias {path}")
                continue
            if member.isdir() and not member.size:
                directories.add(path)
                continue
            if member.type not in (tarfile.REGTYPE, tarfile.AREGTYPE) or member.sparse is not None:
                raise ValueError(f"unsafe app.tar member type for {path}")
            with archive.extractfile(member) as stream:
                body = stream.read()
            scan(body, version, name)
            if body.startswith(b"\x7fELF") or name.startswith("bin/") or ".so" in path.suffixes:
                arm_elf(body, name)
                count += 1
            files[name] = body
    main = "bin/luckfox-tirtc"
    if main not in files or "SHA256SUMS" not in files:
        raise ValueError("app.tar requires bin/luckfox-tirtc and SHA256SUMS")
    require_version(files[main], version, main)
    entries = read_sums(files.pop("SHA256SUMS"))
    # Extra digests name stock libraries and files fetched by the USB installer.
    for name in entries:
        member_path(name)
    for name, body in files.items():
        if entries.get(name) != hashlib.sha256(body).hexdigest():
            raise ValueError(f"app.tar SHA256SUMS mismatch for {name}")
    return count


def usb(data, version):
    remote = {"app.tar", "stock.sha256", "install-stock.sh"}
    required = remote | {"sources.txt", "SHA256SUMS.txt", "install.cmd", "flash.md", "flash.en.md"}
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        names = set()
        for info in archive.infolist():
            name = member_path(info.orig_filename).as_posix()
            if name in names:
                raise ValueError(f"duplicate USB member {name}")
            # The native packer writes permissions without Unix file type bits.
            if (name != info.filename or stat.S_IFMT(info.external_attr >> 16) not in (0, stat.S_IFREG)
                    or info.external_attr & 0x10):
                raise ValueError(f"unsafe USB member {name}")
            names.add(name)
        if names != required:
            raise ValueError(f"unexpected USB inventory, differences {sorted(required ^ names)}")
        kit = {}
        for name in sorted(names):
            body = archive.read(name)
            if not body:
                raise ValueError(f"empty USB member {name}")
            kit[name] = body
            if name != "app.tar":
                scan(body, version, name)
    count = check_tar(kit["app.tar"], version)
    scan(kit["app.tar"], version, "app.tar")
    entries = read_sums(kit["SHA256SUMS.txt"])
    for name in sorted(remote):
        if entries.get(name) != hashlib.sha256(kit[name]).hexdigest():
            raise ValueError(f"USB SHA256SUMS mismatch for {name}")
    return f"RV1106 USB, app.tar, {count} ARM ELF32 hard-float files"
