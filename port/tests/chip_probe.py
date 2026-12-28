# SPDX-License-Identifier: MIT
"""Compile each optional contract alone and together. Run only native binaries."""
import os
from pathlib import Path
import subprocess
import tempfile

PORT = Path(__file__).resolve().parents[1]
HEADERS = "chip coprocessor i2c spi gpio kv_ro hash mem pwm dsi stream pcm display camera codec ota sleep ble_provision kws audio_ready touch tensor".split()


def probe(compiler, language, standard, cross, root):
    flags = [compiler, "-x", language, "-std=" + standard, "-Wall", "-Wextra",
             "-Werror", "-pedantic-errors", "-I", str(PORT / "include")]
    if cross:
        flags.extend(["-mcpu=cortex-m33", "-mthumb", "-ffreestanding", "-c"])
    for name in HEADERS:
        subprocess.run(flags + ["-fsyntax-only", "-"], check=True,
                       input=f'#include "xiaotai/port/{name}.h"\n', text=True)
    target = root / (standard + (".o" if cross else ".exe"))
    sources = [PORT / "tests" / name for name in ("chip_contract.c", "chip_suite.c")]
    if cross:
        for src in sources:
            subprocess.run(flags + [str(src), "-o", str(root / (src.stem + standard + ".o"))],
                           check=True)
    else:
        subprocess.run(flags + [str(src) for src in sources] + ["-o", str(target)], check=True)
        subprocess.run([str(target)], check=True)
    print(standard, len(HEADERS), "headers + fixture", "M33 compile" if cross else "host run")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        for arm in (False, True):
            gcc = os.getenv("XIAOTAI_ARM_GCC", "arm-none-eabi-gcc")
            probe(gcc if arm else "cc", "c", "c11", arm, Path(tmp))
            probe(gcc if arm else "c++", "c++", "c++17", arm, Path(tmp))
