#!/usr/bin/env python3
"""Pack Lua source and install it over the version-gated local USB console."""
import argparse
import hashlib
import hmac
import re
from pathlib import Path

from script_app import install_usb_path

MAX_SOURCE = 4096
MAX_PACKAGE = MAX_SOURCE + 12


def pack(app_id, source):
    if not re.fullmatch(r"[a-z0-9]{6}", app_id):
        raise ValueError("application ID must contain six lowercase ASCII letters or digits")
    if not 0 < len(source) <= MAX_SOURCE or b"\0" in source or source.startswith(b"\x1b"):
        raise ValueError("expected 1–4096 bytes of Lua source")
    source.decode("utf-8")
    return b"LUA1" + app_id.encode("ascii") + b"\x01\x00" + source


def verify(data, expected):
    if len(data) <= 12 or len(data) > MAX_PACKAGE or data[:4] != b"LUA1":
        raise ValueError("invalid Lua source package")
    if pack(data[4:10].decode("ascii"), data[12:]) != data:
        raise ValueError("unsupported Lua host API")
    if not hmac.compare_digest(hashlib.sha256(data).hexdigest(), expected.lower()):
        raise ValueError("SHA-256 mismatch")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    build = commands.add_parser("pack")
    build.add_argument("id")
    build.add_argument("source", type=Path)
    build.add_argument("output", type=Path)
    for name in ("verify", "install-usb"):
        command = commands.add_parser(name)
        command.add_argument("package", type=Path)
        command.add_argument("sha256")
        if name == "install-usb":
            command.add_argument("--route", choices=("local", "companion"), default="local")
            command.add_argument("--port", required=True)
            command.add_argument("--firmware", required=True)
            command.add_argument("--capture-dir", type=Path)
    args = parser.parse_args()
    try:
        if args.command == "pack":
            with args.source.open("rb") as source:
                data = pack(args.id, source.read(MAX_SOURCE + 1))
            args.output.write_bytes(data)
            print(hashlib.sha256(data).hexdigest())
        else:
            with args.package.open("rb") as package:
                data = package.read(MAX_PACKAGE + 1)
            verify(data, args.sha256)
            if args.command == "install-usb":
                install_usb_path(args.port, data, args.sha256, args.route, args.firmware, args.capture_dir)
                print(f"installed {args.package.name} on {args.firmware}")
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
