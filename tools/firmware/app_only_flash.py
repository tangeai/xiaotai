#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check an ESP-IDF build against its partition table and print the command
that writes only the application, never the region a board's own system keeps.

Boards such as ESP-Mosaico keep their factory system (bootloader, settings,
recovery app) in the first 2 MB; the xiaotai app goes into one app slot. Others
keep their bootloader, partition table and settings (nvs, with Wi-Fi and
binding) below their only app slot, e.g. 0x10000 on the Waveshare ESP32-P4
boards (--protect-below 0x10000). The build's flash_args would also write the
bootloader, the partition table and otadata. This tool checks that the built
partition table equals the project's partitions.csv, that the app lands in its
slot above the protected boundary and fits, and prints the esptool command for
the app alone. It never flashes.

    python tools/firmware/app_only_flash.py BUILD_DIR --project PROJECT_DIR [--port PORT]
        [--protect-below 0x200000] [--before default-reset|no-reset] [--after watchdog-reset|hard-reset|no-reset]

--before no-reset is for a chip already waiting in its download mode on the ROM's
own USB port (ESP-Mosaico): resetting from that port restarts the board's own
system, which comes back as another USB device and drops the connection.
"""
import argparse
import csv
import json
from pathlib import Path
import struct
import sys

PROTECT_BELOW = 0x200000
BEFORE = ("default-reset", "no-reset")
AFTER = ("watchdog-reset", "hard-reset", "no-reset")
ENTRY = struct.Struct("<2sBBII16sI")
TYPES = {"app": 0x00, "data": 0x01}
SUBTYPES = {
    "app": {"factory": 0x00, "test": 0x20, **{f"ota_{i}": 0x10 + i for i in range(16)}},
    "data": {"ota": 0x00, "phy": 0x01, "nvs": 0x02, "coredump": 0x03, "nvs_keys": 0x04,
             "efuse": 0x05, "undefined": 0x06, "fat": 0x81, "spiffs": 0x82, "littlefs": 0x83},
}


class PlanError(ValueError):
    pass


def number(text):
    text = text.strip().upper()
    scale = 1
    if text.endswith("K"):
        text, scale = text[:-1], 1024
    elif text.endswith("M"):
        text, scale = text[:-1], 1024 * 1024
    return int(text, 0) * scale


def read_csv(path):
    rows = []
    with open(path, encoding="utf-8") as stream:
        for row in csv.reader(line for line in stream if line.strip() and not line.lstrip().startswith("#")):
            name, kind, subtype, offset, size = (cell.strip() for cell in row[:5])
            rows.append((name, TYPES[kind], SUBTYPES[kind][subtype], number(offset), number(size)))
    return rows


def read_table(path):
    data = Path(path).read_bytes()
    rows = []
    for start in range(0, len(data) - ENTRY.size + 1, ENTRY.size):
        magic, kind, subtype, offset, size, label, _flags = ENTRY.unpack_from(data, start)
        if magic != b"\xaa\x50":
            break
        rows.append((label.rstrip(b"\0").decode("ascii"), kind, subtype, offset, size))
    if not rows:
        raise PlanError(f"{path}: no partition entries")
    return rows


def plan(build, project, port="PORT", protect_below=PROTECT_BELOW, before=None, after="watchdog-reset"):
    build, project = Path(build), Path(project)
    if before is not None and before not in BEFORE:
        raise PlanError(f"--before must be one of {', '.join(BEFORE)}")
    if after not in AFTER:
        raise PlanError(f"--after must be one of {', '.join(AFTER)}")
    args = json.loads((build / "flasher_args.json").read_text(encoding="utf-8"))
    table = read_table(build / "partition_table" / "partition-table.bin")
    expected = read_csv(project / "partitions.csv")
    if table != expected:
        raise PlanError("built partition table differs from partitions.csv")
    app_offset = int(args["app"]["offset"], 0)
    app_file = build / args["app"]["file"]
    if app_offset < protect_below:
        raise PlanError(f"app offset 0x{app_offset:x} is inside the protected first 0x{protect_below:x} bytes")
    slots = [row for row in table if row[1] == TYPES["app"] and row[3] == app_offset]
    if not slots:
        raise PlanError(f"no app partition starts at 0x{app_offset:x}")
    name, _, subtype, offset, size = slots[0]
    app_size = app_file.stat().st_size
    if app_size > size:
        raise PlanError(f"app is 0x{app_size:x} bytes, slot {name} holds 0x{size:x}")
    extra = args["extra_esptool_args"]
    command = ["python", "-m", "esptool", "--chip", extra["chip"], "-p", port,
               "--before", before or extra.get("before", "default-reset"), "--after", after]
    if extra.get("stub") is False:
        command.append("--no-stub")
    command += ["write-flash", f"0x{app_offset:x}", str(app_file)]
    return {"slot": name, "offset": offset, "size": size, "app_size": app_size,
            "skipped": sorted(k for k in args["flash_files"] if int(k, 0) < protect_below),
            "command": command}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("build")
    parser.add_argument("--project", required=True)
    parser.add_argument("--port", default="PORT")
    parser.add_argument("--protect-below", type=lambda text: int(text, 0), default=PROTECT_BELOW,
                        help="never write below this offset (default 0x200000)")
    parser.add_argument("--before", choices=BEFORE, help="default: the build's (default-reset)")
    parser.add_argument("--after", choices=AFTER, default="watchdog-reset")
    args = parser.parse_args(argv)
    try:
        result = plan(args.build, args.project, args.port, args.protect_below, args.before, args.after)
    except (PlanError, OSError, KeyError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    print(f"OK: partition table matches partitions.csv; app 0x{result['app_size']:x} bytes into "
          f"{result['slot']} @ 0x{result['offset']:x} (holds 0x{result['size']:x})")
    print("not written (protected): " + ", ".join(result["skipped"]))
    print(" ".join(result["command"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
