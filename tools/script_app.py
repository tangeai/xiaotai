#!/usr/bin/env python3
"""Build, download and prepare local-console installation of XAP1 packages."""
import argparse
from contextlib import ExitStack
import hashlib
import hmac
import json
import os
from pathlib import Path
import re
import secrets
import struct
import time
from urllib.parse import urlparse
from urllib.request import urlopen

MAX_PACKAGE = 12 + 8 * 192
USB_REPLY_TIMEOUT = 12
USB_REPLY_LIMIT = 65536
USB_APPEND_BYTES = 20
PROMPT = b"starter> "
WATCHDOG = re.compile(rb"E \(\d+\) task_wdt: ")
WATCHDOG_STACK = re.compile(rb"Backtrace:(?: +0x[\da-fA-F]+:0x[\da-fA-F]+)+ *")
CSI = re.compile(rb"\x1b\[[0-?]*[ -/]*[@-~]")
FIRMWARE_ID = re.compile(
    rb"Firmware: version=([!-~]+) built=[A-Za-z]{3} +[0-9]{1,2} [0-9]{4}"
    rb" [0-9]{2}:[0-9]{2}:[0-9]{2} elf-sha256=[0-9a-f]{8,64}"
)
OPS = {
    "set": (1, "ri"), "copy": (2, "rr"), "add": (3, "rrr"),
    "addi": (4, "rri"), "divi": (5, "rri"), "modi": (6, "rri"),
    "iflt": (7, "rrl"), "ifeq": (8, "rrl"), "jump": (9, "l"),
    "rect": (10, "ri"), "round": (11, "ri"), "send": (12, "r"),
    "min": (13, "rrr"),
}


def build(source):
    name = source["id"]
    if not re.fullmatch("[a-z]{6}", name):
        raise ValueError("expected a six-letter lowercase app ID")
    registers = {f"r{i}": i for i in range(24)}
    registers.update(x=24, y=25, tick=26, connected=27, remote=28)
    for alias, register in source.get("registers", {}).items():
        if alias in registers or register not in range(24):
            raise ValueError(f"invalid register alias {alias}")
        registers[alias] = register
    labels, code = {}, []
    for entry in source["scene"]:
        if isinstance(entry, str):
            if entry in labels:
                raise ValueError(f"duplicate label {entry}")
            labels[entry] = len(code)
        else:
            code.append(entry)
    if not 1 <= len(code) <= 192:
        raise ValueError("expected 1 to 192 instructions")
    payload = bytearray(struct.pack("<4s6sH", b"XAP1", name.encode("ascii"), len(code)))
    for pc, (op, *args) in enumerate(code):
        opcode, kinds = OPS[op]
        if len(args) != len(kinds):
            raise ValueError(f"wrong argument count for {op} at {pc}")
        regs, value = [], 0
        for kind, arg in zip(kinds, args):
            if kind == "r":
                regs.append(registers[arg])
            elif kind == "l":
                value = labels[arg]
                if value <= pc:
                    raise ValueError(f"backward jump at {pc}")
            else:
                value = int(arg, 0) if isinstance(arg, str) else arg
        if opcode in (1, 2, 3, 4, 5, 6, 13) and regs[0] >= 24:
            raise ValueError(f"read-only register at {pc}")
        if opcode in (5, 6) and value <= 0:
            raise ValueError(f"divisor must be positive at {pc}")
        if opcode in (10, 11) and (regs[0] > 25 or not 0 <= value <= 0xffffff):
            raise ValueError(f"invalid draw at {pc}")
        payload.extend(struct.pack("<BBBBi", opcode, *(regs + [0] * (3 - len(regs))), value))
    return bytes(payload)


def verify(data, expected):
    if not 12 <= len(data) <= MAX_PACKAGE:
        raise ValueError("invalid package header or length")
    magic, app_id, count = struct.unpack_from("<4s6sH", data)
    if (magic != b"XAP1" or not re.fullmatch(rb"[a-z]{6}", app_id)
            or not 1 <= count <= 192 or len(data) != 12 + 8 * count):
        raise ValueError("invalid package header or length")
    if not hmac.compare_digest(hashlib.sha256(data).hexdigest(), expected.lower()):
        raise ValueError("SHA-256 mismatch")


def console_commands(data, digest, route, *, append_bytes=128):
    yield f"script-app begin {route} {digest.lower()}"
    for offset in range(0, len(data), append_bytes):
        yield f"script-app append {offset} {data[offset:offset + append_bytes].hex()}"
    yield "script-app install"


def open_private_capture(path):
    return os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb", buffering=0)


class USBConsole:
    def __init__(self, port, rx_capture, tx_capture):
        self.port = port
        self.rx_capture = rx_capture
        self.tx_capture = tx_capture
        self.pending = b""
        self.usb_reset = False

    def exchange(self, command, name, response, *, echo=False, clear=False, acknowledged=False):
        # Ctrl-U clears the line in ANSI mode. DEL clears a partial line even
        # in dumb mode, which ignores Ctrl-U. Do not submit the old line.
        prefix = b"\x15" + b"\x7f" * 511 if clear else b""
        wire = prefix + command + b"\r"
        # Transfer lines are bounded below the 256-byte receive ring.
        # Submit each complete line in one write, without host gaps.
        quantum = len(wire) if acknowledged else 64
        for offset in range(0, len(wire), quantum):
            packet = wire[offset:offset + quantum]
            count = self.port.write(packet)
            if self.tx_capture is not None:
                self.tx_capture.write(packet[:count])
            if count != len(packet):
                raise ValueError(f"short write for {name} ({offset + count}/{len(wire)} bytes)")
            if offset + len(packet) < len(wire):
                time.sleep(.01)

        deadline = time.monotonic() + USB_REPLY_TIMEOUT
        received = len(self.pending)
        watchdog_tail = None
        watchdog_stack_seen = False
        while time.monotonic() < deadline and received <= USB_REPLY_LIMIT:
            line, newline, remaining = self.pending.partition(b"\n")
            if not newline:
                chunk = self.port.read(min(self.port.in_waiting or 1, 4096))
                if self.rx_capture is not None:
                    self.rx_capture.write(chunk)
                self.pending += chunk
                received += len(chunk)
                continue

            self.pending = remaining
            line = line.removesuffix(b"\r")
            if line.startswith(b"rst:0x15 (USB_UART_CHIP_RESET),boot:"):
                self.usb_reset = True
            if acknowledged and line == b"Unrecognized command":
                raise ValueError(f"{name} interrupted: console rejected command")
            if echo:
                # ANSI mode redraws the input after a carriage return. Dumb
                # mode can concatenate several prompts without a newline.
                line = CSI.sub(b"", line).rsplit(b"\r", 1)[-1]
                while line.startswith(PROMPT):
                    line = line[len(PROMPT):].lstrip(b" ")
                if watchdog_tail is not None:
                    if WATCHDOG_STACK.fullmatch(line):
                        watchdog_stack_seen = True
                        continue
                    if not line or WATCHDOG.match(line):
                        continue
                    if watchdog_stack_seen and line == watchdog_tail:
                        echo = False
                        watchdog_tail = None
                        continue
                    watchdog_tail = None
                if acknowledged and command.startswith(b"script-app append "):
                    watchdog = WATCHDOG.search(line)
                    if watchdog and 0 < watchdog.start() < len(command) and command.startswith(line[:watchdog.start()]):
                        if line[watchdog.end():].startswith(b"Task watchdog got triggered."):
                            watchdog_tail = command[watchdog.start():]
                            watchdog_stack_seen = False
                            continue
                if acknowledged and line.startswith(b"script-app ") and PROMPT in line:
                    raise ValueError(f"{name} interrupted: prompt inside command echo")
                if line == command:
                    echo = False
            elif match := response.fullmatch(line):
                return match

        if received > USB_REPLY_LIMIT:
            raise ValueError(f"{name}: reply exceeded byte limit")
        raise TimeoutError(f"{name}: reply timed out")


def verify_usb_firmware(console, firmware, *, allow_reset_recovery=True):
    # The ordered REPL stream may already contain complete version replies.
    # Wait for a fresh, unpredictable echo and its response before querying.
    for attempt in range(2):
        marker = b"xap-sync-" + secrets.token_hex(8).encode("ascii")
        try:
            console.exchange(marker, "console synchronization", re.compile(b"Unrecognized command"),
                             echo=True, clear=True)
            break
        except TimeoutError:
            # Some USB opens reset the ESP32-S3. Only redo synchronization if
            # the ROM reported that reset, before requesting a version or package write.
            if attempt or not allow_reset_recovery or not console.usb_reset:
                raise
    observed = console.exchange(b"version", "version", FIRMWARE_ID, echo=True)
    if observed[1].decode("ascii") != firmware:
        raise ValueError("connected firmware does not match --firmware")
    return observed[0]


def transfer_usb(console, data, digest, route):
    result = re.compile(rb"script-app (requested|rejected: ESP_[A-Z0-9_]+)")
    for command in console_commands(data, digest, route, append_bytes=USB_APPEND_BYTES):
        words = command.split()
        name = " ".join(words[1:3]) if words[1] == "append" else words[1]
        reply = console.exchange(command.encode("ascii"), name, result, echo=True, acknowledged=True)
        if reply[1] != b"requested":
            raise ValueError(f"{name} failed: {reply[0].decode('ascii')}")


def install_usb(serial_port, data, digest, route, firmware, *, rx_capture=None, tx_capture=None):
    console = USBConsole(serial_port, rx_capture, tx_capture)
    verify_usb_firmware(console, firmware)
    transfer_usb(console, data, digest, route)


def install_usb_path(port_name, data, digest, route, firmware, capture_dir):
    try:
        import serial
    except ImportError as error:
        raise ValueError("install-usb requires pyserial") from error
    with ExitStack() as stack:
        rx_capture = tx_capture = None
        if capture_dir is not None:
            capture_dir.mkdir(mode=0o700)
            rx_capture = stack.enter_context(open_private_capture(capture_dir / "rx.bin"))
            tx_capture = stack.enter_context(open_private_capture(capture_dir / "tx.bin"))
        port = stack.enter_context(serial.Serial(
            port=None, baudrate=115200, timeout=.1, write_timeout=3, exclusive=True
        ))
        port.dtr = port.rts = False
        port.port = port_name
        port.open()
        install_usb(port, data, digest, route, firmware,
                    rx_capture=rx_capture, tx_capture=tx_capture)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    compiler = commands.add_parser("build")
    compiler.add_argument("source", type=Path)
    compiler.add_argument("output", type=Path)
    fetch = commands.add_parser("fetch")
    fetch.add_argument("url")
    fetch.add_argument("sha256")
    fetch.add_argument("output", type=Path)
    console = commands.add_parser("console")
    console.add_argument("package", type=Path)
    console.add_argument("sha256")
    console.add_argument("--route", choices=("local", "companion"), default="local")
    usb = commands.add_parser("install-usb")
    usb.add_argument("package", type=Path)
    usb.add_argument("sha256")
    usb.add_argument("--route", choices=("local", "companion"), default="local")
    usb.add_argument("--port", required=True)
    usb.add_argument("--firmware", required=True)
    usb.add_argument("--capture-dir", type=Path, help="new private directory for raw USB RX/TX bytes")
    args = parser.parse_args()
    try:
        if args.command == "build":
            data = build(json.loads(args.source.read_text(encoding="utf-8")))
            args.output.write_bytes(data)
            print(hashlib.sha256(data).hexdigest())
        elif args.command == "fetch":
            if urlparse(args.url).scheme != "https":
                raise ValueError("fetch requires HTTPS")
            with urlopen(args.url, timeout=15) as response:
                if urlparse(response.url).scheme != "https":
                    raise ValueError("fetch requires HTTPS after redirects")
                data = response.read(MAX_PACKAGE + 1)
            verify(data, args.sha256)
            args.output.write_bytes(data)
        else:
            with args.package.open("rb") as file:
                data = file.read(MAX_PACKAGE + 1)
            verify(data, args.sha256)
            if args.command == "console":
                print("\n".join(console_commands(data, args.sha256, args.route)))
            else:
                install_usb_path(args.port, data, args.sha256, args.route,
                                 args.firmware, args.capture_dir)
                print(f"installed {args.package.name} on {args.firmware}")
    except (OSError, ValueError, KeyError, TypeError, struct.error) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
