# SPDX-License-Identifier: MIT
"""Link the shared C11 users with the Windows BR28 toolchain. Never run the ELF."""

import hashlib
import os
from pathlib import Path
import re
import subprocess
import tempfile

PORT = Path(__file__).resolve().parents[2]
HELPERS = {f"__sync_{op}_{width}" for width in (1, 4)
           for op in ("lock_test_and_set", "val_compare_and_swap")}


def require(ok, message):
    if not ok:
        raise SystemExit(message)


def verify(path, expected):
    with path.open("rb") as f:
        require(hashlib.file_digest(f, "sha256").hexdigest() == expected,
                f"Unexpected SHA-256 for {path.name}")


def check(tc, work):
    tools = tc / "bin"
    lib = tc / "pi32v2-lib/r3-large"
    runtime = lib / "libcompiler-rt.a"
    verify(tools / "clang.exe", "08499e083b797f6652122a1e76bac7195bc112e74073525c1cb0e12f68929ec6")
    verify(tools / "pi32v2-lto-wrapper.exe", "ff78492bbc19f0f2a1751319e332fdcba43a368319685d58da6c5e15e16f9bb7")
    verify(lib / "libc.a", "9421760d0e9e8fdc283d8a2bbb9754aa3a846cafe98974b91d14b30f4d2a23a3")
    verify(runtime, "d91de93147d28e47deb9537c7b7b8d9d01ce7d1640eee955e2ae344d7107a6b0")
    env = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"])

    def run(tool, *args, negative=False):
        proc = subprocess.run([tools / (tool + ".exe"), *args], cwd=work, env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              text=True, errors="replace")
        require((proc.returncode != 0) == negative,
                f"{tool} returned {proc.returncode}\n{proc.stdout}")
        return proc.stdout

    flags = ["-target", "pi32v2", "-mcpu=r3", "-integrated-as", "-std=gnu11",
             "-Oz", "-mllvm", "-pi32v2-large-program=true", "-Wall", "-Wextra", "-Werror",
             "-isystem", tc / "pi32v2-include", "-I", PORT / "include", "-I", PORT / "common",
             "-I", PORT / "byle/include", '-DXIAOTAI_PORT_ATOMIC_HEADER="xiaotai_atomic_port.h"']
    for unit in ("kv_worker", "log_gate"):
        source = PORT / "common" / (unit + ".c")
        run("clang", *flags, "-c", source, "-o", unit + ".o")
        run("clang", *flags, "-S", "-emit-llvm", source, "-o", unit + ".ll")
        ir = (work / (unit + ".ll")).read_text(encoding="utf-8")
        orders = set(re.findall(r"(load|store) atomic i(\d+)\b.*? (\w+), align", ir))
        expected = {("load", "32", "seq_cst"), ("store", "32", "seq_cst")}
        if unit == "log_gate":
            expected.add(("load", "32", "monotonic"))
            for width in ("8", "32"):
                expected.update({("load", width, "acquire"), ("store", width, "release")})
        require(expected <= orders, f"{unit}: missing atomic IR {expected - orders}")

    # Other port and SDK references are expected at the relocatable link stage.
    def unresolved(obj):
        return set(re.findall(r"\bU (__(?:sync|atomic)_\w+)", run("llvm-nm", "-u", obj)))

    run("pi32v2-ld", "-r", "kv_worker.o", "log_gate.o", "-o", "users.o")
    require(unresolved("users.o") == HELPERS, "Unexpected BR28 atomic dependencies")
    run("pi32v2-ld", "-r", "users.o", runtime, "-o", "resolved.o")
    require(not unresolved("resolved.o"), "Unresolved atomic references after -r")
    print("PASS C11 IR and relocatable link (kv_worker + log_gate)")

    # Root real readers and writers so LTO cannot discard all atomic accesses.
    run("clang", *flags, "-flto", "-c", PORT / "common/log_gate.c", "-o", "log.bc.o")
    link = ["log.bc.o", "--plugin-opt=mcpu=r3", "--plugin-opt=-pi32v2-large-program=true",
            "--gc-sections", "-e", "xiaotai_log_set_module_level", "-u", "xiaotai_log_enabled",
            lib / "libc.a"]
    failed = run("pi32v2-lto-wrapper", "-o", "missing.elf", *link, negative=True)
    require(HELPERS <= set(re.findall(r"undefined reference to .(__sync_\w+)'", failed)),
            "Missing-runtime control failed for an unexpected reason\n" + failed)
    run("pi32v2-lto-wrapper", "-o", "log.elf", *link, runtime)
    require(not run("llvm-nm", "-u", "log.elf").strip(), "Undefined symbols in log.elf")
    symbols = run("llvm-nm", "log.elf")
    code = run("llvm-objdump", "-d", "log.elf")
    for helper in HELPERS:
        require(re.search(rf" T {helper}$", symbols, re.M) and
                re.search(rf"\bcall .*<{helper}\b", code), f"Missing definition or call: {helper}")
    print("PASS LTO negative control and log.elf (4 helpers called, no undefined symbols)")


if __name__ == "__main__":
    require(os.getenv("BYLE_PI32_DIR"), "Set BYLE_PI32_DIR to the installed pi32 directory")
    with tempfile.TemporaryDirectory() as tmp:
        check(Path(os.environ["BYLE_PI32_DIR"]).resolve(), Path(tmp))
