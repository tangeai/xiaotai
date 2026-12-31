#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check an ESP-IDF build against its partition table and print the command
that writes the application and, for dual-slot trials only, one otadata sector.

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
        [--board-partition-table PT_BIN] [--board-otadata OTADATA_BIN]

A layout with two app slots needs both files read back from the board. The app
then goes into the slot the board is not running, and a second command marks it
as new in otadata: if it restarts before it confirms itself, the bootloader
starts the old firmware again. That needs a bootloader built with
CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE on the board. Only the inactive sector
of the board's data/ota partition may be written below --protect-below.

--board-partition-table checks the write against the table the board really
has, read back from it beforehand (esptool read-flash 0x8000 0xc00 PT_BIN):
every entry's magic and the table's MD5 row must be valid, the board must have
the build's app slot (same name) at the build's offset, the image (rounded up
to the 4 KiB sectors esptool erases) must fit that slot and must not reach into
any other partition of the board (assets, a second app, settings). Each refusal
names the exact difference in bytes. A board flashed with another layout than
the project's partitions.csv is thus caught before anything is written.

--before no-reset is for a chip already waiting in its download mode on the ROM's
own USB port (ESP-Mosaico): resetting from that port restarts the board's own
system, which comes back as another USB device and drops the connection.
"""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import shlex
import struct
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gen_otadata  # noqa: E402

PROTECT_BELOW = 0x200000
BEFORE = ("default-reset", "no-reset")
AFTER = ("watchdog-reset", "hard-reset", "no-reset")
ENTRY = struct.Struct("<2sBBII16sI")
ENTRY_MAGIC = b"\xaa\x50"
MD5_MAGIC = b"\xeb\xeb"
SECTOR = 0x1000
FIRST_PARTITION = 0x9000  # after the partition table at 0x8000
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
            value = SUBTYPES[kind].get(subtype)
            if value is None and kind == "data":
                try:
                    value = int(subtype, 0)
                except ValueError as exc:
                    raise PlanError(f"{name}: invalid data subtype {subtype}") from exc
            if value is None or not 0 <= value <= 0xff:
                raise PlanError(f"{name}: invalid {kind} subtype {subtype}")
            rows.append((name, TYPES[kind], value, number(offset), number(size)))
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


def read_board_table(path):
    """The partition table read back from a board: strict, unlike read_table.

    Entries until the MD5 row (magic EB EB, 14 bytes 0xFF, then the MD5 of all
    entries before it); after it, and after the last entry, only 0xFF. A bad
    magic, a wrong MD5, a missing MD5 row or no entry at all is refused."""
    data = Path(path).read_bytes()
    rows = []
    checked = False
    for start in range(0, len(data) - ENTRY.size + 1, ENTRY.size):
        chunk = data[start:start + ENTRY.size]
        magic = chunk[:2]
        if checked or magic == b"\xff\xff":
            if chunk != b"\xff" * ENTRY.size:
                raise PlanError(f"{path}: bad magic {magic.hex()} at entry {start // ENTRY.size} (0x{start:x}) "
                                "after the end of the table")
            continue
        if magic == MD5_MAGIC:
            if chunk[2:16] != b"\xff" * 14:
                raise PlanError(f"{path}: malformed MD5 row at 0x{start:x}")
            want, got = chunk[16:], hashlib.md5(data[:start]).digest()
            if want != got:
                raise PlanError(f"{path}: MD5 mismatch at 0x{start:x}: table says {want.hex()}, "
                                f"entries hash to {got.hex()}")
            checked = True
            continue
        if magic != ENTRY_MAGIC:
            raise PlanError(f"{path}: bad magic {magic.hex()} at entry {start // ENTRY.size} (0x{start:x})")
        _, kind, subtype, offset, size, label, _flags = ENTRY.unpack(chunk)
        try:
            name = label.rstrip(b"\0").decode("ascii")
        except UnicodeDecodeError as error:
            raise PlanError(f"{path}: entry {start // ENTRY.size} has a label that is not ASCII") from error
        rows.append((name, kind, subtype, offset, size))
    if not rows:
        raise PlanError(f"{path}: no partition entries")
    if not checked:
        raise PlanError(f"{path}: no MD5 row: cannot tell a whole table from a damaged one")
    return rows


def check_write(kind, offset, size, protect_below=FIRST_PARTITION):
    boundary = max(FIRST_PARTITION, protect_below)
    if offset < boundary:
        raise PlanError(f"{kind} offset 0x{offset:x} is inside the protected first 0x{boundary:x} bytes")
    if offset % SECTOR:
        raise PlanError(f"{kind} offset 0x{offset:x} is not sector aligned")
    if size <= 0:
        raise PlanError(f"{kind} size must be positive")


def check_board(board, slot, app_offset, app_size, protect_below=FIRST_PARTITION):
    """Refuses a write that the board's own table does not hold; returns the board's slot."""
    def describe(rows):
        return ", ".join(f"{row[0]} @0x{row[3]:x} (0x{row[4]:x})" for row in rows) or "none"

    check_write("app", app_offset, app_size, protect_below)
    apps = [row for row in board if row[1] == TYPES["app"]]
    same = [row for row in apps if row[0] == slot]
    if not same:
        raise PlanError(f"board has no app slot {slot}; its app slots: {describe(apps)}")
    name, _, _, offset, size = same[0]
    if offset != app_offset:
        raise PlanError(f"offset mismatch: board slot {name} starts at 0x{offset:x}, the build writes at "
                        f"0x{app_offset:x} (0x{abs(offset - app_offset):x} bytes apart)")
    if app_size > size:
        raise PlanError(f"image does not fit: 0x{app_size:x} bytes into board slot {name} of 0x{size:x} "
                        f"(0x{app_size - size:x} bytes over)")
    check_erase_bounds(board, same[0], app_offset, app_size, scope="board")
    return same[0]


def check_erase_bounds(table, slot, app_offset, app_size, scope="board"):
    name, _, _, offset, size = slot
    end = app_offset + (app_size + SECTOR - 1) // SECTOR * SECTOR
    check_overlap(table, slot, app_offset, end, scope=scope)
    if end > offset + size:
        prefix = f"{scope} " if scope else ""
        raise PlanError(f"sector erase ends at 0x{end:x} beyond {prefix}slot {name}")


def check_overlap(board, target, start, end, scope="board"):
    prefix = f"{scope} " if scope else ""
    for other in board:
        if other is target:
            continue
        other_end = other[3] + other[4]
        if other[3] < end and start < other_end:
            overlap = min(end, other_end) - max(start, other[3])
            raise PlanError(f"overlap: writing 0x{start:x}..0x{end:x} would overwrite 0x{overlap:x} bytes of "
                            f"{prefix}partition {other[0]} @0x{other[3]:x} (0x{other[4]:x})")


def ota_slots(table):
    return sorted((row for row in table if row[1] == TYPES["app"] and 0x10 <= row[2] <= 0x1f), key=lambda row: row[2])


def trial(board, path):
    """The slot the board is not running, and the otadata sector that starts it on trial."""
    slots = ota_slots(board)
    where = [row for row in board if row[1:3] == (TYPES["data"], SUBTYPES["data"]["ota"])]
    if len(slots) < 2 or len(where) != 1:
        raise PlanError("the board's partition table has no second app slot or no otadata")
    data = Path(path).read_bytes()
    if not len(data) == where[0][4] == gen_otadata.OTADATA_PARTITION_SIZE:
        raise PlanError(f"{path}: 0x{len(data):x} bytes, the board's otadata holds 0x{where[0][4]:x}")
    # The app boundary does not apply here. Both sectors must belong exclusively to data/ota.
    start, size = where[0][3:5]
    check_write("otadata", start, size)
    check_overlap(board, where[0], start, start + size)
    active = gen_otadata.active_entry(data)
    if active is None:
        raise PlanError(f"{path}: names no running slot; let the board start once, then read otadata again")
    sector, sequence, state = active
    running, spare = slots[(sequence - 1) % len(slots)], slots[sequence % len(slots)]
    if state not in (gen_otadata.ESP_OTA_IMG_VALID, gen_otadata.ESP_OTA_IMG_UNDEFINED):
        raise PlanError(f"{running[0]} has not confirmed itself yet, so it is no fallback; "
                        "let it run until it does, then read otadata again")
    offset = start + (1 - sector) * SECTOR
    if not start <= offset <= start + size - SECTOR:
        raise PlanError("trial sector outside board otadata")
    return spare, {"running": running[0], "offset": offset,
                   "data": gen_otadata.otadata_entry(sequence + 1, gen_otadata.ESP_OTA_IMG_NEW).ljust(SECTOR, b"\xff")}


def plan(build, project, port="PORT", protect_below=PROTECT_BELOW, before=None, after="watchdog-reset",
         board_table=None, board_otadata=None):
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
    app_size = app_file.stat().st_size
    check_write("app", app_offset, app_size, protect_below)
    slots = [row for row in table if row[1] == TYPES["app"] and row[3] == app_offset]
    if not slots:
        raise PlanError(f"no app partition starts at 0x{app_offset:x}")
    name, _, subtype, offset, size = slots[0]
    if app_size > size:
        raise PlanError(f"app is 0x{app_size:x} bytes, slot {name} holds 0x{size:x}")
    check_erase_bounds(table, slots[0], app_offset, app_size, scope="")
    two_slots = len(ota_slots(table)) > 1
    if two_slots and (board_table is None or board_otadata is None):
        raise PlanError("this layout has two app slots, and overwriting the running one leaves nothing to fall back "
                        "to: read back the board's partition table and otadata, then pass --board-partition-table "
                        "and --board-otadata")
    board = otadata = None
    rows = read_board_table(board_table) if board_table is not None else None
    board_two_slots = rows is not None and len(ota_slots(rows)) > 1
    if board_two_slots and board_otadata is None:
        raise PlanError("the board's partition table has two app slots, and overwriting the running one leaves "
                        "nothing to fall back to: read back the board's otadata and pass --board-otadata")
    if board_otadata is not None and not (two_slots or board_two_slots):
        raise PlanError("--board-otadata is only for a layout with two app slots")
    if rows is not None:
        board = check_board(rows, name, app_offset, app_size, protect_below)
        if two_slots or board_two_slots:
            spare, otadata = trial(rows, board_otadata)
            board = check_board(rows, spare[0], spare[3], app_size, protect_below)
            name, _, _, offset, size = board
            app_offset = offset
    extra = args["extra_esptool_args"]

    def write(address, file, then):
        return ["python", "-m", "esptool", "--chip", extra["chip"], "-p", port,
                "--before", before or extra.get("before", "default-reset"), "--after", then,
                *(["--no-stub"] if extra.get("stub") is False else []), "write-flash", f"0x{address:x}", str(file)]

    if otadata:
        # A command of its own: otadata may only change once the whole app is written.
        otadata["file"] = build / "otadata_trial.bin"
        otadata["command"] = write(otadata["offset"], otadata["file"], after)
    return {"slot": name, "offset": offset, "size": size, "app_size": app_size,
            "skipped": sorted(k for k in args["flash_files"] if int(k, 0) < protect_below),
            "board_size": board[4] if board else None,
            "command": write(app_offset, app_file, "no-reset" if otadata else after), "otadata": otadata}


def format_command(command):
    if os.name != "nt":
        return shlex.join(command)
    # list2cmdline quotes whitespace, but not cmd.exe operators on their own.
    def quote(arg):
        word = subprocess.list2cmdline([arg])
        if not word.startswith('"') and any(c in arg for c in "&|<>^()"):
            return f'"{word}"'
        return word

    return " ".join(quote(arg) for arg in command)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("build")
    parser.add_argument("--project", required=True)
    parser.add_argument("--port", default="PORT")
    parser.add_argument("--protect-below", type=lambda text: int(text, 0), default=PROTECT_BELOW,
                        help="minimum app offset (default 0x200000); only the board's inactive otadata "
                             "sector may be written below it for a dual-slot trial")
    parser.add_argument("--before", choices=BEFORE, help="default: the build's (default-reset)")
    parser.add_argument("--after", choices=AFTER, default="watchdog-reset")
    parser.add_argument("--board-partition-table", metavar="PT_BIN",
                        help="the table read back from the board at 0x8000; the write must fit it")
    parser.add_argument("--board-otadata", metavar="OTADATA_BIN",
                        help="otadata read back from the board; needed for a layout with two app slots")
    args = parser.parse_args(argv)
    try:
        result = plan(args.build, args.project, args.port, args.protect_below, args.before, args.after,
                      args.board_partition_table, args.board_otadata)
        otadata = result["otadata"]
        if otadata:
            otadata["file"].write_bytes(otadata["data"])
    except (ValueError, OSError, KeyError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    print(f"OK: partition table matches partitions.csv; app 0x{result['app_size']:x} bytes into "
          f"{result['slot']} @ 0x{result['offset']:x} (holds 0x{result['size']:x})")
    if result["board_size"] is not None:
        print(f"OK: board partition table holds it: {result['slot']} @ 0x{result['offset']:x} "
              f"(0x{result['board_size']:x}, 0x{result['board_size'] - result['app_size']:x} bytes left), "
              "no other partition touched")
    print("not written (protected): " + ", ".join(result["skipped"]))
    if otadata:
        print(f"OK: the board runs {otadata['running']}, which stays as it is; the second command writes "
              f"only the inactive data/ota sector at 0x{otadata['offset']:x} and starts "
              f"{result['slot']} on trial. Run it only after the first one succeeded")
    print(format_command(result["command"]))
    if otadata:
        print(format_command(otadata["command"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
