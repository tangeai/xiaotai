#!/usr/bin/env python3
"""Build gate: verify libTiRTC.a and public headers against tirtc.release.pin.

The product consumes the standalone archive unchanged. Reject private firmware
callbacks and dependencies on unavailable BR28 allocation helpers.

Usage:
  check_tirtc_release.py [--check] [--repo PATH] [--nm PATH]
Exit:
  0  libTiRTC.a matches the pin (SHA + symbols)
  1  archive missing / SHA mismatch / symbol missing
"""

from __future__ import annotations

import argparse
import hashlib
import pathlib
import shutil
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
THIRD_PARTY = HERE.parent
REPO = THIRD_PARTY.parent  # xiaotai repo root
PIN = THIRD_PARTY / "tirtc.release.pin"


def parse_pin() -> dict:
    try:
        import tomllib  # type: ignore
        pin = tomllib.loads(PIN.read_text(encoding="utf-8"))
        if [entry["name"] for entry in pin["libs"]] != ["libTiRTC.a"]:
            raise ValueError("expected a single libTiRTC.a")
        if set(pin["headers"]) != {"tiRTC.h", "basedef.h", "tirtc_jl701n.h"}:
            raise ValueError("expected tiRTC.h, basedef.h and tirtc_jl701n.h")
        if pin["recipe"]["profile"] != "standalone":
            raise ValueError("expected a standalone TiRTC release")
        return pin
    except Exception as exc:  # noqa: BLE001
        sys.exit(f"cannot parse {PIN.name}: {exc}")


def sha256(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def check_headers(repo: pathlib.Path, pin: dict) -> None:
    include = (repo / pin["libs"][0]["path"]).parent / "include/tirtc"
    for name, expected in pin["headers"].items():
        path = include / name
        if not path.is_file() or sha256(path) != expected:
            sys.exit(f"TiRTC release {pin['version']}: missing or mismatched header {name}")


def find_nm(arg: str | None) -> str:
    if arg:
        return arg
    env = __import__("os").environ.get("BYLE_TOOL_DIR")
    candidates = []
    if env:
        candidates.append(str(pathlib.Path(env) / "llvm-nm.exe"))
        candidates.append(str(pathlib.Path(env) / "llvm-nm"))
    candidates += [
        "llvm-nm",
        "nm",
    ]
    for cand in candidates:
        if shutil.which(cand):
            return cand
    sys.exit("llvm-nm not found; pass --nm or set BYLE_TOOL_DIR")


def check_symbols(nm: str, path: pathlib.Path, lib: dict) -> list[str]:
    out = subprocess.run([nm, "-g", str(path)], capture_output=True, text=True,
                         encoding="utf-8", errors="replace")
    if out.returncode:
        raise RuntimeError(f"llvm-nm failed for {path.name}")
    defined = set()
    refs = {}
    member = ""
    for line in out.stdout.splitlines():
        line = line.strip()
        if line.endswith(".o:"):
            member = line[:-1]
            continue
        fields = line.split()
        if len(fields) < 2:
            continue
        kind, name = fields[-2:]
        if kind in ("U", "w", "v"):
            refs.setdefault(member, set()).add(name)
        elif kind.isupper():
            defined.add(name)

    imports = set().union(*refs.values()) - defined
    missing = [f"definition {sym}" for sym in lib["symbols"] if sym not in defined]
    forbidden = set(lib.get("forbidden_imports", []))
    prefixes = tuple(lib.get("forbidden_import_prefixes", []))
    missing.extend(f"forbidden external {sym}" for sym in sorted(imports)
                   if sym in forbidden or sym.startswith(prefixes))
    for obj, symbols in lib.get("references", {}).items():
        missing.extend(f"{obj} reference {sym}" for sym in symbols
                       if sym not in refs.get(obj, set()))
    return missing


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true",
                        help="dry run (the check is already read-only)")
    parser.add_argument("--repo", default=str(REPO),
                        help="path to the xiaotai repo root")
    parser.add_argument("--nm", default=None, help="path to llvm-nm")
    args = parser.parse_args()
    repo = pathlib.Path(args.repo)

    pin = parse_pin()
    version = pin.get("version", "?")
    check_headers(repo, pin)
    nm = find_nm(args.nm)

    problems: list[str] = []
    for lib in pin.get("libs", []):
        name = lib["name"]
        rel = lib.get("path", "platforms/byle/third_party/tirtc/lib")
        want = lib["sha256"].strip().lower()
        path = repo / rel / name
        if not path.is_file():
            print(f"MISSING: {name} ({path})")
            problems.append(f"{name}: missing")
            continue
        actual = sha256(path)
        if actual != want:
            print(f"SHA MISMATCH: {name}\n  expected {want}\n  actual   {actual}")
            problems.append(f"{name}: sha mismatch")
            continue
        missing = check_symbols(nm, path, lib)
        if missing:
            for m in missing:
                print(f"SYMBOL CONTRACT: {name}: {m}")
            problems.append(f"{name}: {', '.join(missing)}")
        else:
            print(f"OK: {name} (sha {want[:16]}…, symbols ok)")

    if problems:
        sys.exit(f"TiRTC release check failed ({len(problems)}): {problems}")
    print(f"TiRTC release {version}: libTiRTC.a matches the pin (SHA + symbols)")


if __name__ == "__main__":
    main()
