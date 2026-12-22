#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the actual port objects and linked definitions in a console probe."""
import json
from pathlib import Path
import shlex
import subprocess
import sys


def verify(build):
    cache = dict(line.split("=", 1) for line in (build / "CMakeCache.txt").read_text().splitlines()
                 if line.startswith(("IDF_TARGET:STRING=", "CMAKE_NM:FILEPATH=")))
    target = cache["IDF_TARGET:STRING"]
    if target not in {"esp32s31", "esp32p4", "esp32s3", "esp32c3"}:
        raise SystemExit(f"Unexpected target {target}")
    cdc = target != "esp32c3"
    s31 = target == "esp32s31"
    units = json.loads((build / "compile_commands.json").read_text())
    link_map = (build / "console_target.map").read_text()
    nm = subprocess.check_output([cache["CMAKE_NM:FILEPATH"], "-g", "--defined-only",
                                  build / "console_target.elf"], text=True)
    symbols = {line.split()[-1] for line in nm.splitlines() if line.strip()}
    sources = {"console.c": True, "usb_cdc.c": cdc, "usb_cdc_s31.c": s31}
    for name, expected in sources.items():
        entries = [u for u in units if u["file"].endswith("/port/esp-idf/" + name)]
        linked = f"libxiaotai_port.a({name}.obj)" in link_map
        if len(entries) != int(expected) or linked != expected:
            raise SystemExit(f"{target}: unexpected compilation or link of {name}")
        if expected:
            flags = shlex.split(entries[0]["command"])
            if "-Werror" not in flags or ("-DXIAOTAI_PORT_USB_CDC=1" in flags) != cdc:
                raise SystemExit(f"{target}: wrong flags for {name}")
    if not cdc and any("espressif__esp_tinyusb" in u["command"] for u in units):
        raise SystemExit(f"{target}: unexpected TinyUSB dependency")
    required = {"xiaotai_console_open": True, "usb_cdc_start": cdc, "usb_cdc_download": s31,
                "tinyusb_driver_install": cdc, "tinyusb_cdcacm_init": cdc,
                "esp_vfs_tusb_cdc_register": cdc, "usb_serial_jtag_driver_install": not cdc}
    for symbol, expected in required.items():
        if (symbol in symbols) != expected:
            raise SystemExit(f"{target}: unexpected presence or absence of {symbol}")
    print(target, "OK", *(s for s, needed in required.items() if needed))


if __name__ == "__main__":
    verify(Path(sys.argv[1]))
