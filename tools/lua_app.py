#!/usr/bin/env python3
"""Pack Lua source and install it over the version-gated local USB console."""
import argparse
import hashlib
import hmac
import re
from pathlib import Path

from script_app import install_usb_path

MAX_SOURCE = 8192
MAX_PAYLOAD = 4096
MAX_PACKAGE = MAX_PAYLOAD + 12


def compress(source):
    """Bounded backreferences into earlier bytes; keep source text in the package."""
    encoded = bytearray()
    literal = bytearray()

    def flush():
        if literal:
            encoded.append(len(literal) - 1)
            encoded.extend(literal)
            literal.clear()

    position = 0
    while position < len(source):
        match = -1
        length = 0
        if len(source) - position >= 3:
            prefix = source[position:position + 3]
            match = source.rfind(prefix, 0, position)
            candidate = match
            limit = min(130, len(source) - position)
            for _ in range(24):
                if candidate < 0 or length == limit:
                    break
                span = 3
                while span < limit and source[candidate + span] == source[position + span]:
                    span += 1
                if span > length:
                    match, length = candidate, span
                candidate = source.rfind(prefix, 0, candidate + 2)
        if length >= 4:
            flush()
            encoded.append(0x80 | (length - 3))
            encoded.extend((position - match).to_bytes(2, "little"))
            position += length
        else:
            literal.append(source[position])
            position += 1
            if len(literal) == 128:
                flush()
    flush()
    return len(source).to_bytes(2, "little") + encoded


def compress_compact(source):
    """Fit a tight payload using the same literal and backreference format."""
    end = len(source)
    cost = [0] * (end + 1)
    choices = [None] * end
    for at in range(end - 1, -1, -1):
        # Least encoded bytes from each position to the end.
        literal = min(range(at + 1, min(at + 128, end) + 1),
                      key=lambda stop: stop - at + cost[stop])
        best = 1 + literal - at + cost[literal]
        choices[at] = (literal, 0)
        limit = min(130, end - at)
        if limit >= 3 and at > 0:
            prefix = source[at:at + 3]
            candidate = source.rfind(prefix, 0, at + 2)
            length = distance = 0
            # Longer references also cover every shorter prefix.
            while candidate >= 0 and length < limit:
                span = 3
                while span < limit and source[candidate + span] == source[at + span]:
                    span += 1
                if span > length:
                    length, distance = span, at - candidate
                candidate = source.rfind(prefix, 0, candidate + 2)
            if length >= 3:
                stop = min(range(at + 3, at + length + 1), key=cost.__getitem__)
                if 3 + cost[stop] < best:
                    best = 3 + cost[stop]
                    choices[at] = (stop, distance)
        cost[at] = best
    encoded = bytearray(end.to_bytes(2, "little"))
    at = 0
    while at < end:
        stop, distance = choices[at]
        if distance:
            encoded.append(0x80 | (stop - at - 3))
            encoded.extend(distance.to_bytes(2, "little"))
        else:
            encoded.append(stop - at - 1)
            encoded.extend(source[at:stop])
        at = stop
    return bytes(encoded)


def unpack(payload):
    if len(payload) < 3:
        raise ValueError("truncated compressed source")
    limit = int.from_bytes(payload[:2], "little")
    if not 0 < limit <= MAX_SOURCE:
        raise ValueError("invalid expanded source length")
    output = bytearray()
    at = 2
    while at < len(payload):
        token = payload[at]
        at += 1
        is_reference = token >= 128
        count = (token & 127) + (3 if is_reference else 1)
        stored = 2 if is_reference else count
        if count > limit - len(output) or stored > len(payload) - at:
            raise ValueError("invalid compressed source size")
        if is_reference:
            distance = int.from_bytes(payload[at:at + 2], "little")
            if not 0 < distance <= len(output):
                raise ValueError("invalid source backreference")
            for _ in range(count):
                output.append(output[-distance])
        else:
            output.extend(payload[at:at + count])
        at += stored
    if len(output) != limit:
        raise ValueError("truncated expanded source")
    return bytes(output)


def validate_source(source):
    if not 0 < len(source) <= MAX_SOURCE or b"\0" in source or source.startswith(b"\x1b"):
        raise ValueError("expected 1–8192 bytes of Lua source")
    source.decode("utf-8")


def pack(app_id, source, *, rtc=False):
    if not re.fullmatch(r"[a-z0-9]{6}", app_id):
        raise ValueError("application ID must contain six lowercase ASCII letters or digits")
    validate_source(source)
    header = b"LUA1" + app_id.encode("ascii") + b"\x01"
    flags = 2 if rtc else 0
    if len(source) <= MAX_PAYLOAD:
        return header + bytes([flags]) + source
    compressed = compress(source)
    if len(compressed) > MAX_PAYLOAD:
        compressed = compress_compact(source)
    if len(compressed) > MAX_PAYLOAD:
        raise ValueError("compressed source exceeds 4096-byte storage limit")
    return header + bytes([flags | 1]) + compressed


def verify(data, expected):
    if len(data) <= 12 or len(data) > MAX_PACKAGE or data[:4] != b"LUA1":
        raise ValueError("invalid Lua source package")
    if not hmac.compare_digest(hashlib.sha256(data).hexdigest(), expected.lower()):
        raise ValueError("SHA-256 mismatch")
    if not re.fullmatch(rb"[a-z0-9]{6}", data[4:10]) or data[10] != 1 or data[11] > 3:
        raise ValueError("unsupported Lua host API or package ID")
    validate_source(unpack(data[12:]) if data[11] & 1 else data[12:])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    build = commands.add_parser("pack")
    build.add_argument("id")
    build.add_argument("source", type=Path)
    build.add_argument("output", type=Path)
    build.add_argument("--rtc", action="store_true", help="request permission for authorized companion sessions")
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
                data = pack(args.id, source.read(MAX_SOURCE + 1), rtc=args.rtc)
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
