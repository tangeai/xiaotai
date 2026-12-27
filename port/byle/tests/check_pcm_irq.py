# SPDX-License-Identifier: MIT
"""Check direct calls in the BR28 ADC callback, not task-only PCM atomics."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile

from check_atomic_link import PORT, require, verify


def inspect(tools, obj):
    def read(tool, flag):
        return subprocess.check_output([tools / (tool + ".exe"), flag, obj],
                                       text=True, errors="replace")

    symbols = read("llvm-nm", "-S")
    match = re.search(r"^(\w+) (\w+) t capture$", symbols, re.M)
    require(match, "Missing capture symbol")
    start, size = (int(x, 16) for x in match.groups())
    code = read("llvm-objdump", "-d").split("\ncapture:\n", 1)[-1].split("\n\n", 1)[0]
    require(not re.search(r"\block(set|clr)\b", code), "Raw hardware lock in capture")
    calls = {int(x, 16) for x in re.findall(r"^\s*([\da-f]+):.*\bcall\b", code, re.M)}
    # An unresolved direct call disassembles as call 0. Identify its actual
    # target by the relocation at the same instruction in the same section.
    rel = read("llvm-readobj", "-r").split(" .rela.text {\n", 1)[1].split("}", 1)[0]
    targets = {}
    for line in rel.strip().splitlines():
        addr, kind, name, _ = line.split()
        pc = int(addr, 16)
        if start <= pc < start + size:
            require(not name.startswith(("__sync_", "__atomic_")), f"IRQ helper: {name}")
            if "CALL" in kind:
                targets[pc] = name
    allowed = {"xiaotai_critical_enter", "xiaotai_critical_exit", "xiaotai_time_us",
               "memcpy", "xiaotai_signal_give_from_isr"}
    require(calls == targets.keys() and set(targets.values()) == allowed,
            f"Unexpected capture calls or relocations: {targets}")
    print("PASS capture:", ", ".join(targets.values()))


def check(tc, archive, tmp):
    tools = tc / "bin"
    verify(tools / "clang.exe", "08499e083b797f6652122a1e76bac7195bc112e74073525c1cb0e12f68929ec6")
    verify(tools / "llvm-nm.exe", "12eb85d0d2f890e7ee425ed50646910fd344ae311d4f7b9e9848594f74fcf519")
    verify(tools / "llvm-objdump.exe", "d5504ba6a1a242f4b1f352ab005e444c818bb14353e0d603e34c08742688ffe1")
    verify(tools / "llvm-readobj.exe", "c691535be21419cfa5ad67dbbf33103583f7489d5a6ca538804cd8785b350350")
    pin = json.loads((PORT.parent / "third_party/byle-sdk.pin").read_text(encoding="utf-8"))
    verify(archive, pin["archive_sha256"])
    with tarfile.open(archive, "r:") as sdk:
        for member in sdk:
            if member.isfile() and member.name.endswith((".h", ".inc")):
                sdk.extract(member, tmp, filter="data")

    flags = ["-target", "pi32v2", "-mcpu=r3", "-integrated-as", "-std=gnu11", "-Oz",
             "-Wall", "-Wextra", "-Werror", "-mllvm", "-pi32v2-large-program=true",
             "-DCONFIG_CPU_BR28", "-DCONFIG_UCOS_ENABLE", "-DXIAOTAI_BYLE_PCM=1",
             "-I", PORT / "include", "-I", PORT / "common", "-I", PORT / "byle/include",
             "-isystem", tc / "pi32v2-include"]
    for folder in (".", "system", "system/generic", "driver", "driver/cpu/br28",
                   "driver/cpu/br28/asm", "system/os", "media", "media/media_develop",
                   "media/media_develop/media/cpu/br28"):
        flags.extend(["-isystem", tmp / "include_lib" / folder])
    flags.extend(["-isystem", tmp / "cpu/br28", "-isystem", tmp / "cpu/br28/audio_way"])
    for unit in ("gpio", "pcm"):
        subprocess.run([tools / "clang.exe", *flags, "-c", PORT / f"byle/{unit}.c",
                        "-o", tmp / f"{unit}.o"], check=True)
    inspect(tools, tmp / "pcm.o")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path, help="pinned SDK git archive (tar)")
    args = parser.parse_args()
    require(os.getenv("BYLE_PI32_DIR"), "Set BYLE_PI32_DIR to the installed pi32 directory")
    with tempfile.TemporaryDirectory() as work:
        check(Path(os.environ["BYLE_PI32_DIR"]).resolve(), args.archive, Path(work))
