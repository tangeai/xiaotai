"""Parse post-window script display samples. Partial windows never prove a pass."""

import argparse
import json
import math
import re
from pathlib import Path

HEADER = re.compile(r"compare v=1 id=(\d+) mode=([123]) entry=(\d+) gen=(\d+) mhz=(\d+) n=(\d+) reason=([\w-]+)")
ROW = re.compile(r"compare-row id=(\d+) i=(\d+) seq=(\d+) ms=(\d+) "
                 r"((-?\d+,){3}-?\d+) (.+)")
FIELDS = ("w", "c", "age", "v", "r", "p", "d", "nr", "tick", "res", "probe", "h", "wait", "mask",
          "draw", "defer", "reject-at", "reject-us", "empty", "samples")


def decode(log):
    headers, records = set(), {}
    for line in log.splitlines():
        if match := HEADER.fullmatch(line.strip()):
            headers.add(match.groups())
        elif match := ROW.fullmatch(line.strip()):
            capture, offset, seq, ms, saved, _, fields = match.groups()
            pairs = [item.split("=", 1) for item in fields.split()]
            if tuple(key for key, _ in pairs) != FIELDS:
                raise ValueError("malformed frame fields")
            record = {"sequence": int(seq), "ms": int(ms), "save": list(map(int, saved.split(",")))}
            for key, value in pairs:
                record[key] = (value if key == "reject-at" else list(map(int, value.split(",")))
                               if key in {"defer", "empty", "samples"} else int(value))
            if (record["reject-at"] not in {"none", "hook", "return"} or
                len(record["samples"]) != 8 or len(record["defer"]) != 3 or len(record["empty"]) != 2):
                raise ValueError("malformed observation")
            if records.setdefault((capture, int(offset)), record) != record:
                raise ValueError("conflicting pages")
    if len(headers) != 1:
        raise ValueError("expected a single capture identity")
    capture, mode, entry, generation, mhz, count, reason = headers.pop()
    count = int(count)
    if count>384 or records.keys() != {(capture, i) for i in range(count)}:
        raise ValueError("missing or extra pages")
    rows = [records[capture, i] for i in range(count)]
    if any(a["sequence"]>=b["sequence"] or a["ms"]>b["ms"] for a,b in zip(rows,rows[1:])):
        raise ValueError("non-monotonic frames")
    return {"mode": int(mode), "entry": int(entry), "generation": int(generation),
            "mhz": int(mhz), "reason": reason, "rows": rows}


def percentiles(values):
    values = sorted(values)
    if not values:
        return None
    return {f"p{p}": values[math.ceil(p*len(values)/100)-1] for p in (50, 95, 99, 100)}


def summarize(window):
    rows = window["rows"]
    return {key: value for key, value in window.items() if key != "rows"} | {
        "frames": len(rows), "shown": sum(r["p"] == 1 for r in rows),
        "deferred": sum(r["p"] == 2 for r in rows), "suppressed": sum(r["p"] == 3 for r in rows),
        "cpu_us": percentiles(r["c"] for r in rows if r["v"]),
        "wall_us": percentiles(r["w"] for r in rows),
        "defer_actual_us": percentiles(r["defer"][2] for r in rows if r["defer"][0] and r["defer"][2] != 65535),
        "empty_cpu_us": percentiles(r["empty"][0] for r in rows if r["empty"][0] != 2**32-1),
        "rejects": [r for r in rows if r["p"] == 0],
        "initial_save": rows[0]["save"] if rows else None,
    }


def paired(normal, still):
    if (normal["mode"], still["mode"]) != (1, 2):
        raise ValueError("expected normal then still")
    if any(normal[key] != still[key] for key in ("mhz", "generation")):
        raise ValueError("frequency or package differs")
    inputs = lambda window: [(r["ms"], r["save"]) for r in window["rows"]]
    if not normal["rows"] or inputs(normal) != inputs(still):
        raise ValueError("input time or save trajectory differs")
    return [summarize(normal), summarize(still)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--paired-still", type=Path)
    group.add_argument("--rows", action="store_true")
    args = parser.parse_args()
    window = decode(args.dump.read_text())
    result = paired(window, decode(args.paired_still.read_text())) if args.paired_still else summarize(window)
    if args.rows:
        result["rows"] = window["rows"]
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
