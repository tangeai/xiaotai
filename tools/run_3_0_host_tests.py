#!/usr/bin/env python3
"""Build and run the 3.0 host tests of port/ and common/ (tests/host/).

Two passes, as in the SDK host build: the sanitized pass (ASan + UBSan) runs
every test except the stack measurements, then an unsanitized pass runs only
the tests marked STACK. Each pass must run exactly the tests it registered.

Needs a POSIX host with cmake, ctest and a C compiler. On Windows the script
re-runs itself inside WSL, so `python tools/run_3_0_host_tests.py` works from
either side.

    python tools/run_3_0_host_tests.py              # all tests
    python tools/run_3_0_host_tests.py -R port_     # only matching tests
    python tools/run_3_0_host_tests.py --build-dir /tmp/xt-host --jobs 8
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "tests" / "host"
TEST_LINE = re.compile(r"Test\s+#\d+:\s+(\S+)\s")
DRIVE_PATH = re.compile(r"^[A-Za-z]:[\\/]")
SUMMARY = re.compile(r"(\d+)% tests passed, (\d+) tests failed out of (\d+)")


def wsl_path(path: Path) -> str:
    drive, rest = os.path.splitdrive(str(path))
    return f"/mnt/{drive[0].lower()}{rest.replace(os.sep, '/')}"


def has_lvgl9() -> bool:
    root = os.environ.get("XIAOTAI_HOST_LVGL9", "")
    return bool(root) and (Path(root) / "lvgl.h").is_file()


def rerun_in_wsl(argv: list[str]) -> int:
    wsl = shutil.which("wsl")
    if not wsl:
        print("FAIL: the 3.0 host tests need Linux or WSL (cmake, ctest, gcc)", flush=True)
        return 2
    # A Windows drive path would reach Linux as a relative directory named "C:".
    argv = [wsl_path(Path(value)) if DRIVE_PATH.match(value) else value for value in argv]
    command = [wsl, "-e", "python3", wsl_path(Path(__file__).resolve()), *argv]
    env = {**os.environ, "MSYS_NO_PATHCONV": "1"}
    lvgl9 = env.get("XIAOTAI_HOST_LVGL9", "")
    if lvgl9:
        suffix = "/p" if DRIVE_PATH.match(lvgl9) else ""
        wslenv = [part for part in env.get("WSLENV", "").split(":") if part]
        if not any(part.split("/")[0].upper() == "XIAOTAI_HOST_LVGL9" for part in wslenv):
            wslenv.append(f"XIAOTAI_HOST_LVGL9{suffix}")
            env["WSLENV"] = ":".join(wslenv)
    return subprocess.run(command, env=env).returncode


def step(title: str, command: list[str], cwd: Path | None = None, verbose: bool = False):
    print(f"== {title}", flush=True)
    result = subprocess.run(command, cwd=cwd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if verbose or result.returncode != 0:
        print(result.stdout, end="", flush=True)
    return result


def run_pass(name: str, build: Path, sanitize: bool, args) -> tuple[set[str], int, str | None]:
    lua_ui = sanitize and has_lvgl9()
    configure = ["cmake", "-S", str(SOURCE), "-B", str(build), "-G", args.generator,
                 f"-DXIAOTAI_HOST_SANITIZE={'ON' if sanitize else 'OFF'}",
                 f"-DXIAOTAI_HOST_LUA_UI={'ON' if lua_ui else 'OFF'}"]
    if step(f"{name}: configure", configure, verbose=args.verbose).returncode != 0:
        return set(), 0, f"{name}: configure failed"
    if step(f"{name}: build", ["cmake", "--build", str(build), "--parallel", str(args.jobs)],
            verbose=args.verbose).returncode != 0:
        return set(), 0, f"{name}: build failed"
    tests = ["ctest", "--output-on-failure", "--no-tests=error", "--parallel", str(args.jobs)]
    if not sanitize:
        tests += ["-L", "^stack$"]
    if args.regex:
        tests += ["-R", args.regex]
    env_note = {**os.environ, "ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "halt_on_error=1",
                "XIAOTAI_HOST_LOG_QUIET": "1"}
    print(f"== {name}: tests", flush=True)
    result = subprocess.run(tests, cwd=build, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            env=env_note)
    ran = set(TEST_LINE.findall(result.stdout))
    summary = SUMMARY.search(result.stdout)
    print(summary.group(0) if summary else result.stdout[-2000:], flush=True)
    if result.returncode != 0:
        print(result.stdout, end="", flush=True)
        return ran, len(ran), f"{name}: tests failed"
    return ran, len(ran), None


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build-dir", help="build directory (default: a fresh temporary one)")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    parser.add_argument("-R", "--regex", help="only tests whose name matches")
    parser.add_argument("--generator", default="Ninja" if shutil.which("ninja") else "Unix Makefiles")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args(argv)

    if os.name != "posix":
        return rerun_in_wsl(argv)
    for tool in ("cmake", "ctest"):
        if not shutil.which(tool):
            print(f"FAIL: {tool} not found", flush=True)
            return 2

    if args.build_dir and (DRIVE_PATH.match(args.build_dir) or not Path(args.build_dir).is_absolute()):
        print(f"FAIL: --build-dir must be an absolute POSIX path, got {args.build_dir}", flush=True)
        return 2
    base = Path(args.build_dir) if args.build_dir else Path(tempfile.mkdtemp(prefix="xiaotai-3.0-host-"))
    ran, count, problem = run_pass("sanitized", base / "sanitized", True, args)
    if problem:
        print(f"FAIL: {problem}", flush=True)
        return 1
    stack_manifest = base / "sanitized" / "host-stack-tests.txt"
    expected_stack = set()
    if stack_manifest.is_file():
        expected_stack = set(stack_manifest.read_text(encoding="utf-8").split())
    if args.regex:
        expected_stack = {name for name in expected_stack if re.search(args.regex, name)}
    total = count
    if expected_stack:
        ran_stack, stack_count, problem = run_pass("stack", base / "stack", False, args)
        if problem:
            print(f"FAIL: {problem}", flush=True)
            return 1
        if ran_stack != expected_stack or ran & ran_stack:
            print(f"FAIL: stack pass ran {sorted(ran_stack)}, expected {sorted(expected_stack)}", flush=True)
            return 1
        total += stack_count
    print(f"OK: 3.0 host tests {total}/{total} passed ({count} sanitized, {total - count} stack)", flush=True)
    if not args.build_dir:
        shutil.rmtree(base, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
