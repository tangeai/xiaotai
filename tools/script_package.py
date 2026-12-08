#!/usr/bin/env python3
"""Pack either source language for the same XiaoTai aquarium entry."""
import argparse
import hashlib
import hmac
from pathlib import Path
import re
import struct

from lua_app import compress, compress_compact, unpack, validate_source
from script_app import install_usb_path

HEADER = struct.Struct("<4sBBBB6sHB3s")
MAX_PAYLOAD = 4096
ENGINES = {"lua": 1, "python": 2}
PERMISSIONS = {"rtc": 1, "audio": 2, "video": 4, "ai": 8, "events": 16, "keys": 32}
ENTRY = 1


def pack(engine, app_id, revision, source, permissions=0):
    if not re.fullmatch(r"[a-z0-9]{6}", app_id) or not 0 < revision <= 65535:
        raise ValueError("invalid six-byte application ID or revision")
    if permissions & ~63:
        raise ValueError("invalid permissions")
    validate_source(source)
    packed = compress(source)
    if min(len(packed), len(source)) > MAX_PAYLOAD:
        packed = compress_compact(source)
    flag = int(len(packed) < len(source))
    payload = packed if flag else source
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("package payload exceeds 4096 bytes")
    return HEADER.pack(b"XSA1", ENGINES[engine], 1, flag, ENTRY, app_id.encode(),
                       revision, permissions, bytes(3)) + payload


def verify(data, digest):
    if not HEADER.size < len(data) <= HEADER.size + MAX_PAYLOAD:
        raise ValueError("invalid package size")
    if not hmac.compare_digest(hashlib.sha256(data).hexdigest(), digest.lower()):
        raise ValueError("SHA-256 mismatch")
    magic, engine, api, flag, entry, ident, revision, permissions, reserved = HEADER.unpack_from(data)
    if (magic != b"XSA1" or engine not in ENGINES.values() or api != 1 or flag > 1 or entry != ENTRY
            or not re.fullmatch(rb"[a-z0-9]{6}", ident) or not revision
            or permissions & ~63 or any(reserved)):
        raise ValueError("invalid engine, API, entry, id or permissions")
    source = data[HEADER.size:]
    validate_source(unpack(source) if flag else source)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="cmd", required=True)
    build = commands.add_parser("pack")
    build.add_argument("engine", choices=ENGINES)
    build.add_argument("id")
    build.add_argument("revision", type=int)
    build.add_argument("source", type=Path)
    build.add_argument("output", type=Path)
    build.add_argument("--permission", action="append", choices=PERMISSIONS, default=[])
    for command in ("verify", "install-usb"):
        cmd = commands.add_parser(command)
        cmd.add_argument("package", type=Path)
        cmd.add_argument("sha256")
        if command == "install-usb":
            cmd.add_argument("--port", required=True)
            cmd.add_argument("--firmware", required=True)
            cmd.add_argument("--capture-dir", type=Path)
    args = parser.parse_args()
    try:
        if args.cmd == "pack":
            permissions = sum(PERMISSIONS[key] for key in set(args.permission))
            with args.source.open("rb") as file:
                data = pack(args.engine, args.id, args.revision, file.read(8193), permissions)
            args.output.write_bytes(data)
            print(hashlib.sha256(data).hexdigest())
        else:
            with args.package.open("rb") as file:
                data = file.read(HEADER.size + MAX_PAYLOAD + 1)
            verify(data, args.sha256)
            if args.cmd == "install-usb":
                install_usb_path(args.port,data,args.sha256,"companion",args.firmware,args.capture_dir)
                print(f"installed {args.package.name} on {args.firmware}")
    except (KeyError, OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
