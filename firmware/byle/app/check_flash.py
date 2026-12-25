# SPDX-License-Identifier: MIT
"""Read-only ACE86S layout comparison. Never creates or approves a flash image."""

import argparse
import json
from pathlib import Path
import re
import struct
import subprocess

if __package__:
    from . import link
else:
    import link

# Reference only. The template's VM_LEN is a minimum, not the protected span.
FLASH = 0x400000
SECTOR = 0x1000
VM = 0x2C9000
KWS = 0x3F9000
RESERVED = {
    "VM": (VM, 0x8000, 1),
    "KWSRESIF": (KWS, 0x4000, 1),
    "BTIF": (0x3FE000, SECTOR, 1),
}
# Files counted along with user.bin by the single-bank reference script.
COMPANIONS = ("byletools/cfg_tool.bin", "byletools/p11_code.bin",
              "apps/bylesdk/byle_kws_app/kwsA_source/kwstone.cfg", "byletools/otafiles/nor_ota.bin")
SYSTEM_KEYS = {"UTTX", "UTBD", "UPDATA_CHECK_TIME_OUT", "UPDATA_CHECK_LEVEL",
               "UPDATA_CHECKPIN", "UPDATATX", "UPDATARX", "UPDATABD"}


def number(value):
    if not re.fullmatch(r"0[xX][0-9A-Fa-f]{1,8}|0|[1-9][0-9]{0,9}", value):
        raise ValueError("expected unsigned decimal or hexadecimal")
    return int(value, 0)


def reservations(text):
    # The native script appends one [RESERVED_CONFIG] block per reservation.
    section = None
    fields = {}
    expected = {f"{name}_{field}" for name in RESERVED for field in ("ADR", "LEN", "OPT")}
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith(";"):
            continue
        if line in ("[SYS_CFG_PARAM]", "[RESERVED_CONFIG]"):
            section = line
            continue
        key, sep, value = line.removesuffix(";").partition("=")
        key = key.strip()
        if not sep or key in fields or not value.strip() or ";" in value or "=" in value:
            raise ValueError("invalid or duplicate configuration field")
        if section == "[SYS_CFG_PARAM]" and key in SYSTEM_KEYS:
            fields[key] = value.strip()
        elif section == "[RESERVED_CONFIG]" and key in expected:
            fields[key] = number(value.strip())
        else:
            raise ValueError("unknown section or field in flash configuration")
    if not expected <= fields.keys():
        raise ValueError("incomplete reserved layout")
    return {name: tuple(fields[f"{name}_{key}"] for key in ("ADR", "LEN", "OPT"))
            for name in RESERVED}


def payload_size(root, image):
    total = image
    for relative in COMPANIONS:
        path = root / relative
        if not path.is_file() or not (size := path.stat().st_size):
            raise ValueError(f"missing or empty companion: {relative}")
        total += size
    return total


def check_layout(regions, capacity, erase, payload):
    if capacity != FLASH or erase != SECTOR:
        raise ValueError("unconfirmed or unsupported capacity / erase unit")
    if not 0 < payload < VM:
        raise ValueError("invalid payload or protected VM reached")
    end = (payload + erase - 1) // erase * erase
    for start, size, _ in sorted(regions.values()):
        if start < end or start % erase or size % erase or size <= 0 or start + size > capacity:
            raise ValueError("overlapping, unaligned or out-of-range reservation")
        end = start + size
    if regions != RESERVED:
        raise ValueError("reservation or retention policy differs from reference")


def image_size(symbols, sections):
    # SDK concatenation order. RAM addresses of .data and .data_code are
    # distinct from their source locations in the linked image.
    entry = 0x06000120
    cursor = entry
    for name in ("text", "data", "data_code"):
        size, address = sections["." + name]
        if (size <= 0 or symbols[name + "_size"] != size or symbols[name + "_begin"] != cursor
                or address != (entry if name == "text" else symbols[name + "_addr"])):
            raise ValueError("unexpected section size, address or load order")
        cursor += size
    if symbols["_start"] != entry or symbols["CODE_BEG"] != entry or cursor != symbols["aec_begin"]:
        raise ValueError("unexpected SDK entry or overlay boundary")
    if cursor - entry >= VM:
        raise ValueError("linked content exceeds the legacy payload budget")
    return cursor - entry


def inspect(folder):
    report = json.loads((folder / "budget.json").read_text(encoding="utf-8"))
    if report["sdk"] != link.PIN["commit"]:
        raise ValueError("wrong SDK")
    elf = folder / "boot.elf"
    link.verify(elf, report["sha256"]["boot.elf"])
    with elf.open("rb") as stream:
        header = stream.read(28)
    if (header[:6] != b"\x7fELF\x01\x01" or len(header) != 28
            or struct.unpack_from("<HHI", header, 16) != (2, 0xf1, 1)
            or struct.unpack_from("<I", header, 24)[0] != 0x06000120):
        raise ValueError("unexpected BR28 executable")
    tools = link.toolchain() / "bin"
    link.verify_readers(tools)
    nm = subprocess.check_output([tools / "llvm-nm.exe", "-n", elf], text=True)
    symbols = {name: int(value, 16) for value, name in re.findall(r"^([0-9a-f]+) \w (\S+)$", nm, re.M)}
    dump = subprocess.check_output([tools / "llvm-objdump.exe", "-h", elf], text=True)
    sections = {}
    for line in dump.splitlines():
        if not re.match(r"^\s*\d+\s", line) or line.split()[0] == "0":
            continue
        _, name, size, addr, *flags = line.split()
        if name in sections:
            raise ValueError("duplicate ELF section")
        if (flags or int(addr, 16)) and int(size, 16) and name not in {
                ".text", ".data", ".data_code", ".mmu_tlb", ".boot_info", ".irq_stack",
                ".bss", ".overlay_moveable", ".ram0_empty0"}:
            raise ValueError("unaccounted ELF section")
        sections[name] = (int(size, 16), int(addr, 16))
    return image_size(symbols, sections)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True, help="verified link.py output directory")
    parser.add_argument("--config", type=Path, help="existing native flash_config.ini")
    parser.add_argument("--flash-bytes", type=number)
    parser.add_argument("--erase-bytes", type=number)
    parser.add_argument("--assets", type=Path, help="root with single-bank reference resources")
    args = parser.parse_args()
    try:
        size = inspect(args.build)
        print(f"Linked sections: {size} bytes. Protect [0x{VM:X}, 0x{FLASH:X}).")
        if None in (args.config, args.flash_bytes, args.erase_bytes, args.assets):
            raise ValueError("missing configuration, geometry or reference resources")
        regions = reservations(args.config.read_text(encoding="utf-8-sig"))
        payload = payload_size(args.assets, size)
        check_layout(regions, args.flash_bytes, args.erase_bytes, payload)
        print(f"Single-bank reference payload estimate: {payload} bytes before alignment.")
    except (KeyError, OSError, TypeError, ValueError, subprocess.CalledProcessError) as exc:
        parser.error(f"layout unverified: {exc}")
    print("Comparison only. Do not flash. Physical offsets, erase policy and VM recovery unverified.")


if __name__ == "__main__":
    main()
