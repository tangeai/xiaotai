#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Audit static memory against a pinned board build.

Use --board ID --map BUILD/xiaotai_app.map [--json | --markdown].
Deltas are in bytes relative to the baseline, not free heap or capacity.
Limits are inclusive. Flash sections and the optional sibling xiaotai_app.bin
(including RAM copies, headers and padding) are measured independently.
Exit 1 for violations, 2 for invalid input.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from firmware.platforms.esp_idf_reconcile import (  # noqa: E402
    OUTPUT_SECTION, number, section_region,
)

# Keep RTC/SPM exclusions in sync with the inline filter in section_region().
EXCLUDED_SECTION_SUFFIXES = (".dummy", "_dummy", "_noload", ".text_end", ".heap_start", ".tbss")
BASELINE = Path(__file__).with_name("memory_budget_baseline.json")
INTERNAL = ("dram_data", "dram_bss", "dram_other", "iram", "rtc", "spm")
FLASH = ("flash_text", "flash_rodata", "flash_other")
FIELDS = (*INTERNAL, "psram_bss", *FLASH)
LEVELS = ("PASS", "WARN", "FAIL")
HEADER_TAIL = re.compile(r"(?:[ \t]+load address 0x[\da-fA-F]+)?[ \t]*$", re.M)
# IDF uses -fdata-sections. Named input sections identify file-local
# variables. Linker script wildcards and unallocated symbols do not.
OWNER = r"[\w.-]+\.a\([\w.-]+\.(?:o|obj)\)"
INPUT = re.compile(
    r"^[ \t]+\.(?:\w+\.)?(?:s?bss|s?data)\.(\w+)\s+0x[\da-fA-F]+\s+(0x[\da-fA-F]+)"
    rf"[ \t]+(?:[^\n]*[/\\])?({OWNER})", re.M
)


def quad_rules(fragment: Path) -> list[str]:
    """Read symbol mappings in the template and generated quad_state.lf."""
    text = fragment.read_text(encoding="utf-8")
    if not re.search(r"\[scheme:quad_state\]\s+entries:\s+bss\s*->\s*extern_ram\b", text):
        raise ValueError("expected quad_state bss -> extern_ram")
    result = []
    for block in re.split(r"^\[mapping:\w+\]", text, flags=re.M)[1:]:
        match = re.match(r"\s*archive:\s*([\w.-]+\.a)\s+entries:\s*(.*)", block, re.S)
        if not match:
            raise ValueError("invalid quad_state mapping")
        for line in match[2].splitlines():
            line = line.partition("#")[0].strip()
            if not line:
                continue
            rule = re.fullmatch(r"(\w+):(\w+)\s+\(quad_state\)", line)
            if not rule:
                raise ValueError(f"invalid quad_state rule: {line}")
            result.append(f"{match[1]}({rule[1]}.c.obj):{rule[2]}")
    if not result or len(set(result)) != len(result):
        raise ValueError("empty or duplicate quad_state mapping")
    return result


def metric(section: str) -> str | None:
    # Apply the same exclusions to extra regions such as RTC and SPM.
    if section.endswith(EXCLUDED_SECTION_SUFFIXES):
        return None
    region = section_region(section)
    if region == "IRAM":
        return "iram"
    if region == "DRAM" or section in (".bss", ".sbss", ".data", ".sdata"):
        if section.endswith((".bss", ".sbss")):
            return "dram_bss"
        if section.endswith((".data", ".sdata")):
            return "dram_data"
        return "dram_other"
    if section.startswith((".rtc.", ".rtc_")):
        return "rtc"
    if section.startswith(".spm."):
        return "spm"
    if region == "PSRAM" and section.endswith(".bss"):
        return "psram_bss"
    if region == "Flash":
        return {".flash.text": "flash_text", ".flash.rodata": "flash_rodata"}.get(section, "flash_other")
    return None


def placement_rules(path, pinned):
    resolved = path.resolve()
    # Detached maps rely on the baseline. In a build tree check both lists:
    # losing a linker rule must not also remove the symbol from the audit.
    fragment = resolved.parent.parent / "project/main/quad_state.lf"
    if resolved.parent.name != "build" or not fragment.parent.is_dir():
        return dict.fromkeys(pinned, "baseline")
    staged = quad_rules(fragment) if fragment.is_file() else []
    rules = {rule: "matched" if rule in staged else "not staged" for rule in pinned}
    for rule in staged:
        rules.setdefault(rule, "not baselined")
    return rules


def placements(rules, rows):
    result = []
    for rule, mapping in rules.items():
        # Prefer exact matches. Only use names to diagnose missing objects:
        # unrelated translation units may have their own static s_state.
        candidates = rows[rule.split(":")[1]]
        hits = [hit for hit in candidates if hit[0] == rule] or candidates
        if not hits:
            result.append(dict(target=rule, actual=None, mapping=mapping, section="missing", bytes=0, status="FAIL"))
        for actual, section, size in hits:
            ok = (mapping in ("baseline", "matched") and actual == rule and len(hits) == 1
                  and section == ".ext_ram.bss" and size > 0)
            result.append(dict(target=rule, actual=actual, mapping=mapping, section=section, bytes=size,
                               status="PASS" if ok else "FAIL"))
    return result


def parse_idf(path: Path, plan: dict):
    rules = placement_rules(path, plan["quad_state"])
    # Discarded input sections may contain identically named objects.
    text = path.read_text(encoding="utf-8").partition("Linker script and memory map")[2]
    sections = list(re.finditer(r"^(\.\S+)", text, re.M))
    values = dict.fromkeys(FIELDS, 0)
    rows = {rule.split(":")[1]: [] for rule in rules}
    for index, match in enumerate(sections):
        section = match[1]
        key = metric(section)
        if key is None:
            continue
        end = sections[index + 1].start() if index + 1 < len(sections) else len(text)
        header = OUTPUT_SECTION.match(text, match.start(), end)
        if not header:
            # GNU ld may print just the name and an unused wildcard.
            # Never treat malformed inline or wrapped sizes as empty.
            tail, _, body = text[match.end():end].partition("\n")
            if not tail.strip() and (not body.strip() or re.match(r"\s*(?:\*|KEEP)\s*\(", body)):
                continue
        if not header or not HEADER_TAIL.match(text, header.end()):
            raise ValueError(f"invalid linker map section: {section}")
        values[key] += int(header[2], 16)
        if rows and key in (*INTERNAL, "psram_bss"):
            for symbol, length, owner in INPUT.findall(text, header.end(), end):
                if symbol in rows:
                    rows[symbol].append((f"{owner}:{symbol}", section, int(length, 16)))
    for key in ("iram", "dram_data", "dram_bss", "flash_text", "flash_rodata"):
        if not values[key]:
            raise ValueError(f"invalid linker map: missing or empty {key}")
    binary = path.with_name("xiaotai_app.bin")
    if binary.exists():
        values["app_bin"] = binary.stat().st_size
        if not binary.is_file() or not values["app_bin"]:
            raise ValueError("invalid xiaotai_app.bin")
    return values, placements(rules, rows)


# Each platform reader returns byte counts and a list of checked placements.
PARSERS = {"esp-idf": parse_idf}


def load_board(path: Path, board: str) -> dict:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or number(data, "version") != 1 or not isinstance(data.get("boards"), dict):
        raise ValueError("invalid baseline version or boards")
    if board not in data["boards"]:
        raise ValueError(f"unknown board: {board}")
    plan = data["boards"][board]
    if not isinstance(plan, dict) or plan.get("platform") not in PARSERS:
        raise ValueError("unsupported baseline platform")
    for key in (*FIELDS, "app_bin"):
        number(plan["bytes"], key)
    if not isinstance(plan["limits"], dict) or set(plan["limits"]) != {"internal_ram", "flash"}:
        raise ValueError("expected internal_ram and flash limits")
    for key in ("internal_ram", "flash"):
        limit = plan["limits"][key]
        if number(limit, "warn") >= number(limit, "fail"):
            raise ValueError(f"{key} requires warn < fail")
    rules = plan["quad_state"]
    if not isinstance(rules, list) or any(not isinstance(r, str) or not re.fullmatch(OWNER + r":\w+", r)
                                         for r in rules) or len(set(rules)) != len(rules):
        raise ValueError("invalid quad_state targets")
    return plan


def totals(values):
    return dict(values, internal_ram=sum(values[k] for k in INTERNAL), flash=sum(values[k] for k in FLASH))


def audit(board: str, path: Path, plan: dict) -> dict:
    values, checks = PARSERS[plan["platform"]](path, plan)
    baseline = totals(plan["bytes"])
    metrics = {}
    for key, value in totals(values).items():
        delta = value - baseline[key]
        limit = plan["limits"].get("flash" if key == "app_bin" else key)
        status = "PASS"
        if limit and delta > limit["warn"]:
            status = "FAIL" if delta > limit["fail"] else "WARN"
        metrics[key] = dict(bytes=value, baseline=baseline[key], delta=delta, status=status)
    status = max((row["status"] for row in [*metrics.values(), *checks]), key=LEVELS.index)
    return dict(board=board, platform=plan["platform"], status=status, metrics=metrics,
                limits=plan["limits"], quad_state=checks)


def markdown(report: dict) -> str:
    lines = [f"### {report['board']} ({report['platform']}) — {report['status']}", "",
             "| Metric | Bytes | Baseline | Delta | WARN / FAIL above | Result |",
             "|---|---:|---:|---:|---:|---|"]
    for key, row in report["metrics"].items():
        limit = report["limits"].get("flash" if key == "app_bin" else key)
        thresholds = f"{limit['warn']} / {limit['fail']}" if limit else "—"
        lines.append(f"| {key} | {row['bytes']} | {row['baseline']} | {row['delta']:+} | "
                     f"{thresholds} | {row['status']} |")
    if report["quad_state"]:
        lines += ["", "| quad_state target | Mapping | Section | Bytes | Result |", "|---|---|---|---:|---|"]
        for row in report["quad_state"]:
            target = row["target"]
            if row["actual"] and row["actual"] != target:
                target += " → " + row["actual"]
            lines.append(f"| `{target}` | {row['mapping']} | `{row['section']}` | {row['bytes']} | {row['status']} |")
    else:
        lines += ["", "quad_state: not enabled for this board."]
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", required=True)
    parser.add_argument("--map", required=True, type=Path)
    parser.add_argument("--baseline", default=BASELINE, type=Path)
    output = parser.add_mutually_exclusive_group()
    output.add_argument("--json", action="store_true", help="machine-readable report (default)")
    output.add_argument("--markdown", action="store_true", help="GitHub Actions step summary")
    args = parser.parse_args()
    try:
        report = audit(args.board, args.map, load_board(args.baseline, args.board))
    except (OSError, ValueError, TypeError, KeyError) as exc:
        parser.error(f"invalid audit input: {exc}")
    print(markdown(report) if args.markdown else json.dumps(report, sort_keys=True, indent=2))
    return int(report["status"] == "FAIL")


if __name__ == "__main__":
    sys.exit(main())
