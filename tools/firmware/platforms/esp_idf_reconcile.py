#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare generated budget.json with an ESP-IDF map, size-components or CI size.json."""
import argparse
import json
from pathlib import Path
import re
import sys

LIMIT_PERCENT = 15
# GNU ld output sections start in column zero. Input sections, fills and
# symbols are indented. Long output section names occupy a line of their own.
OUTPUT_SECTION = re.compile(r"^(\.\S+)\s+0x[\da-fA-F]+\s+(0x[\da-fA-F]+)\b", re.M)
EXCLUDED_SECTION_SUFFIXES = (".dummy", "_dummy", "_noload", ".text_end", ".heap_start", ".tbss")


def number(data, key):
    if not isinstance(data, dict) or type(data.get(key)) is not int or data[key] < 0:
        raise ValueError(f"expected nonnegative integer bytes for {key}")
    return data[key]


def prediction(report, iram):
    total = report["total"]
    costs = report.get("components", {})
    result = {}
    split = "iram_bytes" in total or "dram_bytes" in total
    if split and iram is not None:
        raise ValueError("--iram-bytes conflicts with a split prediction")
    labels = ("IRAM", "DRAM") if split else ("IRAM+DRAM",)
    for label in ("Flash", *labels, "PSRAM"):
        key = "ram_bytes" if label == "IRAM+DRAM" else label.lower() + "_bytes"
        size = number(total, key)
        # Neither board reservations nor the factory prefix/padding are linked.
        for name in ("reserved", "partitions"):
            item = costs.get(name, {})
            if key in item:
                size -= number(item, key)
        if size < 0:
            raise ValueError(f"{key} smaller than reservations")
        result[label] = size
    if iram is not None:
        ram = result["IRAM+DRAM"]
        if not 0 <= iram <= ram:
            raise ValueError("--iram-bytes outside available ram_bytes")
        return {"Flash": result["Flash"], "IRAM": iram, "DRAM": ram - iram, "PSRAM": result["PSRAM"]}
    return result


def section_region(section):
    if section.endswith(EXCLUDED_SECTION_SUFFIXES):
        return None
    if section.startswith((".flash.", ".irom", ".drom", ".eh_frame")):
        return "Flash"
    if section.startswith((".iram", ".vectors")):
        return "IRAM"
    if section.startswith((".dram", ".noinit")):
        return "DRAM"
    if section.startswith((".ext_ram", ".psram", ".external_ram")):
        return "PSRAM"
    return None


def by_section(sections):
    """Approximate image payload from loadable sections, including initialized RAM."""
    result = {"Flash": 0, "IRAM": 0, "DRAM": 0, "PSRAM": 0}
    seen = set()
    for section, size in sections:
        region = section_region(section)
        if not region:
            continue
        seen.add(region)
        result[region] += size
        if region != "Flash" and not re.search(r"(?:\.bss|noinit)(?:\.|$)", section):
            result["Flash"] += size
    if not {"Flash", "IRAM", "DRAM"} <= seen:
        raise ValueError("missing Flash/IRAM/DRAM output sections")
    return result


def archive_sections(archives):
    """IDF json lists sections per archive. json2 nests them under memory_types."""
    for name, archive in archives.items():
        if "memory_types" not in archive:
            number(archive, "flash_total")
            number(archive, "ram_st_total")
            for key in archive:
                if key.startswith("."):
                    yield key, number(archive, key)
            continue
        for region, data in archive["memory_types"].items():
            count = 0
            for key, section in data["sections"].items():
                size = number(section, "size")
                count += size
                yield key, size
            if count != number(data, "size"):
                raise ValueError(f"inconsistent section sum for {name}/{region}")


def layout_summary(report):
    # CI augments IDF's image payload (total_size) with actual binary size.
    # Its flash_bytes field denotes chip capacity.
    flash = number(report, "bin_bytes" if "bin_bytes" in report else "total_size")
    result = {"Flash": flash, "IRAM": 0, "DRAM": 0, "PSRAM": 0}
    seen = set()
    for region in report["layout"]:
        name = region["name"]
        used = number(region, "used")
        if name in seen:
            raise ValueError(f"duplicate region {name}")
        seen.add(name)
        if name in ("External RAM", "PSRAM"):
            result["PSRAM"] += used
        elif name == "IRAM" or (name == "DRAM" and "parts" not in region):
            result[name] += used
        elif name in ("DIRAM", "DRAM"):
            # C3 reports its shared memory as DRAM. IDF abbreviates .iram0.text to .text.
            count = 0
            for key, part in region["parts"].items():
                size = number(part, "size")
                count += size
                instruction = key.startswith(".iram") or key in (".text", ".vectors")
                if instruction:
                    seen.add("instruction parts")
                result["IRAM" if instruction else "DRAM"] += size
            if count != used:
                raise ValueError(f"{name} parts do not match used")
    if not seen.intersection({"DRAM", "DIRAM"}) or not seen.intersection({"IRAM", "instruction parts"}):
        raise ValueError("missing internal RAM layout")
    return result


def actual(path):
    text = path.read_text(encoding="utf-8")
    if path.suffix == ".map":
        return by_section((key, int(size, 16)) for key, size in OUTPUT_SECTION.findall(text))
    report = json.loads(text)
    if "layout" in report:
        return layout_summary(report)
    return by_section(archive_sections(report))


def compare(plan, linked):
    failed = False
    print("Region       Predicted       Linked        Delta     Deviation    Result")
    for region, estimate in plan.items():
        if region == "IRAM+DRAM":
            for key in ("IRAM", "DRAM"):
                print(f"{key:<11} {'-':>10} {linked[key]:>12} {'-':>12} {'-':>13}    combined")
            measured = linked["IRAM"] + linked["DRAM"]
        else:
            measured = linked[region]
        delta = measured - estimate
        exceeds = abs(delta) * 100 > estimate * LIMIT_PERCENT
        failed |= exceeds
        percent = f"{delta / estimate:+.2%}" if estimate else ("n/a" if delta else "0.00%")
        print(f"{region:<11} {estimate:>10} {measured:>12} {delta:>+12} {percent:>13}    "
              f"{'FAIL' if exceeds else 'PASS'}")
    return int(failed)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("budget", type=Path, help="generated budget.json or total with iram_bytes and dram_bytes")
    parser.add_argument("linked", type=Path, help="app.map, size-components JSON or CI size.json")
    parser.add_argument("--iram-bytes", type=int, help="planned IRAM share of unreserved ram_bytes")
    args = parser.parse_args()
    try:
        plan = prediction(json.loads(args.budget.read_text(encoding="utf-8")), args.iram_bytes)
        return compare(plan, actual(args.linked))
    except (ValueError, OSError, KeyError, TypeError, AttributeError, OverflowError) as error:
        parser.error(f"invalid budget or linker input: {error}")


if __name__ == "__main__":
    sys.exit(main())
