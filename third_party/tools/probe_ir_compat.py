#!/usr/bin/env python3
"""IR compatibility probe (READ-ONLY): dry-run the awk rewrite rules and count hits.

Check patch_stack_pool.awk against the vendor system archive. The separate
TiRTC release gate verifies the prebuilt library digest and symbol contract.

Usage:
  probe_ir_compat.py [--repo PATH] [--sdk PATH] [--tool-dir PATH] [--awk PATH]
Exit:
  0  every rule hit its expected count
  1  at least one rule missed (prints which / expected / actual)
"""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

REPO_DEFAULT = pathlib.Path(__file__).resolve().parent.parent.parent  # xiaotai
TOOL_DIR_DEFAULT = os.environ.get("BYLE_TOOL_DIR")
SDK_DEFAULT = os.environ.get("BYLE_SDK_DIR")

# (awk, member, archive_rel, mode, rules: var -> expected)
TARGETS = [
    ("patch_stack_pool.awk", "heap_mmu.c.o", "cpu/br28/liba/system.a", "stack",
     {"registry_info": 1, "registry_global": 1, "bitmap": 1, "end_address": 1,
      "byte_count": 1, "bounds": 2, "loop_start": 1, "dumps": 4}),
    ("patch_stack_pool.awk", "vmalloc.c.o", "cpu/br28/liba/system.a", "heap",
     {"heap_start": 1, "physical_report": 2, "physical_compare": 2,
      "physical_branch": 2}),
]

# Count variables printed by the injected probe line, per awk script.
COUNTERS = {
    "patch_stack_pool.awk":
        ["registry_info", "registry_global", "bitmap", "end_address",
         "byte_count", "bounds", "loop_start", "dumps",
         "heap_start", "physical_report", "physical_compare", "physical_branch"],
}


def find_tool(name: str, dirs: list[str]) -> str:
    for d in dirs:
        if not d:
            continue
        cand = str(pathlib.Path(d) / name)
        if shutil.which(cand):
            return cand
    if shutil.which(name):
        return name
    sys.exit(f"{name} not found; pass --tool-dir / --awk")


def inject_counters(awk_path: pathlib.Path) -> str:
    """Return the awk source with a PROBE_COUNTS line added inside END{}."""
    src = awk_path.read_text(encoding="utf-8")
    counters = COUNTERS[awk_path.name]
    tokens = ['"PROBE_COUNTS"']
    for c in counters:
        tokens.append(f'" {c}="')
        tokens.append(c)
    expr = " ".join(tokens)
    probe_line = f'    print {expr} > "/dev/stderr"\n'
    if "END {" not in src:
        sys.exit(f"no END block in {awk_path}")
    return src.replace("END {\n", "END {\n" + probe_line, 1)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", default=str(REPO_DEFAULT),
                    help="path to the xiaotai repo root")
    ap.add_argument("--sdk", default=SDK_DEFAULT, required=not SDK_DEFAULT,
                    help="path to the SDK checkout (for system.a)")
    ap.add_argument("--tool-dir", default=TOOL_DIR_DEFAULT,
                    help="pi32v2 toolchain dir (llvm-ar, clang)")
    ap.add_argument("--awk", default=None, help="path to awk")
    args = ap.parse_args()
    repo = pathlib.Path(args.repo)
    sdk = pathlib.Path(args.sdk)
    exe = ".exe" if os.name == "nt" else ""
    ar = find_tool(f"llvm-ar{exe}", [args.tool_dir])
    clang = find_tool(f"clang{exe}", [args.tool_dir])
    awk = args.awk or find_tool("awk", [])
    tools = repo / "firmware/byle/br28/ace86s-xiaotai/tools"

    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        tmpd = pathlib.Path(tmp)
        for awk_name, member, archive_rel, mode, rules in TARGETS:
            archive = (repo if archive_rel.startswith("platforms")
                       else sdk) / archive_rel
            label = f"{awk_name} [{member}]"
            if not archive.is_file():
                print(f"FAIL: {label}: archive missing {archive}")
                failed += 1
                continue
            x = subprocess.run([ar, "x", str(archive), member], cwd=str(tmpd),
                               capture_output=True)
            if x.returncode != 0:
                print(f"FAIL: {label}: extract failed")
                failed += 1
                continue
            ll = tmpd / f"{member}.ll"
            e = subprocess.run([clang, "-target", "pi32v2", "-mcpu=r3", "-S",
                                "-emit-llvm", "-x", "ir", str(tmpd / member),
                                "-o", str(ll)], capture_output=True)
            if e.returncode != 0:
                print(f"FAIL: {label}: clang IR failed:\n"
                      f"{e.stderr.decode('utf-8', 'replace')[:400]}")
                failed += 1
                continue
            inj = tmpd / f"{awk_name}.probe.awk"
            inj.write_text(inject_counters(tools / awk_name), encoding="utf-8")
            a = subprocess.run([awk] + (["-v", f"mode={mode}"] if mode else []) +
                               ["-f", str(inj), str(ll)], capture_output=True)
            stderr = a.stderr.decode("utf-8", "replace")
            m = re.search(r"PROBE_COUNTS (.*)", stderr)
            if not m:
                print(f"FAIL: {label}: no counters; stderr={stderr.strip()[:200]}")
                failed += 1
                continue
            actual = dict(tok.split("=", 1) for tok in m.group(1).split()
                          if "=" in tok)
            bad = []
            for var, want in rules.items():
                got = int(actual.get(var, 0))
                if got != want:
                    bad.append(f"{var}=期望{want}/实际{got}")
                    failed += 1
                print(f"{label} {mode or '-'}  {var}: 期望 {want} / 实际 {got} / "
                      f"{'OK' if got == want else 'MISS'}")
            if bad:
                print(f"  => FAIL: {'; '.join(bad)}")

    if failed:
        sys.exit(f"IR compat probe failed: {failed} mismatch(es)")
    print("IR compat probe: all rewrite points hit")


if __name__ == "__main__":
    main()
