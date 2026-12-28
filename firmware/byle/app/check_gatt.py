# SPDX-License-Identifier: MIT
"""Isolated BR28 BLE discovery, operations and GATT registration. No radio startup."""
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

import link


def inspect(asm):
    # Inspect the SDK argument registers, not just the presence of the symbols.
    asm = re.sub(r"[ \t]*;.*", "", asm)
    body = asm.partition("\nbyle_gatt_open:\n")[2].partition(".size")[0]
    for callee, args in (("sys_timer_add", {1: "expire"}),
                         ("att_server_init", {0: "profile", 1: "read_att", 2: "write_att"}),
                         ("hci_event_callback_set", {0: "packet"})):
        before, call, body = body.partition("call " + callee)
        link.require(call, f"Missing call to {callee}")
        for reg, symbol in args.items():
            values = re.findall(rf"\br{reg} = (\S+)", before)
            link.require(values and values[-1] == symbol, f"Missing {symbol} at {callee}")
    for caller, callee in (("write_att", "byle_ble_rx_feed"), ("expire", "byle_ble_rx_expire"),
                           ("byle_gatt_notify", "att_server_notify")):
        body = asm.partition(f"\n{caller}:\n")[2].partition(".size")[0]
        link.require("call " + callee in body, f"Missing {caller} -> {callee}")


def check_calls(path, asm):
    # The pinned objdump labels unresolved calls 'Unknown'. Read ELF32 RELA
    # directly so calls pulled in by unrelated library code cannot qualify.
    data = path.read_bytes()
    link.require(data[:6] == b"\x7fELF\x01\x01", "Expected little-endian ELF32")
    offset, = struct.unpack_from("<I", data, 32)
    stride, count = struct.unpack_from("<HH", data, 46)
    sections = [struct.unpack_from("<10I", data, offset + i * stride) for i in range(count)]

    def records(section, fmt):
        return struct.iter_unpack(fmt, data[section[4]:section[4] + section[5]])

    table = next(s for s in sections if s[1] == 2)
    strings = sections[table[6]][4]
    symbols = list(records(table, "<IIIBBH"))
    names = [data[strings + s[0]:].split(b"\0", 1)[0] for s in symbols]
    def symbol(name):
        link.require(name in names, f"Missing BLE symbol {name!r}")
        return symbols[names.index(name)][1:]

    def refs(name):
        start, size, _, _, index = symbol(name)
        return [(pc - start, info & 255, names[info >> 8], add)
                for rel in sections if rel[1] == 4 and rel[7] == index
                for pc, info, add in records(rel, "<IIi") if start <= pc < start + size]

    # Resolved calls within .text have no relocation. Use the exact callee
    # address, including the SDK's predicated "call ... } <name : addr>".
    for caller, target in ((b"xiaotai_chip_query", b"byle_ble_provision_cap"),
                           (b"provision_open", b"byle_gatt_open"),
                           (b"provision_receive", b"byle_ble_rx_take"),
                           (b"provision_reply", b"byle_gatt_notify"),
                           (b"provision_close", b"byle_gatt_close")):
        body = asm.partition("\n" + caller.decode() + ":\n")[2].partition("\n\n")[0]
        calls = re.findall(r"\bcall\s+-?\d+\s*\}?\s*<(\w+) : ([0-9a-f]+) >", body)
        link.require(any(n == target.decode() and int(addr, 16) == symbol(target)[0] for n, addr in calls),
                     f"Missing BLE call from {caller.decode()}")

    # Check the concrete capability and all four ops slots, not just names.
    cap, ops = b"byle_ble_provision_cap.cap", b"byle_ble_provision_cap.ops"
    link.require(any(n == cap and add == 0 for _, _, n, add in refs(b"byle_ble_provision_cap")),
                 "Missing BLE capability reference")
    link.require(refs(cap) == [(32, 8, ops, 0)], "Wrong BLE ops address")
    entries = (b"provision_open", b"provision_receive", b"provision_reply", b"provision_close")
    link.require(sorted(refs(ops)) == [(i * 4, 11, n, 0) for i, n in enumerate(entries)],
                 "Wrong BLE ops slots")

    for entry, expected in ((b"byle_gatt_open", [b"sys_timer_add", b"att_server_init", b"hci_event_callback_set"]),
                            (b"byle_gatt_notify", [b"att_server_notify"])):
        calls = [n for _, kind, n, _ in refs(entry) if kind == 4 and n in expected]
        link.require(calls == expected, f"Wrong LTO calls in {entry!r}")


def check(sdk, tc):
    tools, lib = link.verify_toolchain(tc)
    port = link.ROOT / "port"
    args = ["-target", "pi32v2", "-mcpu=r3", "-integrated-as", "-Oz", "-Wall", "-Wextra", "-Werror",
            "-mllvm", "-pi32v2-large-program=true", "-DCONFIG_CPU_BR28", "-DCONFIG_UCOS_ENABLE",
            "-I", port / "include", "-I", port / "byle/include", "-I", port / "common",
            "-isystem", tc / "pi32v2-include"]
    for sub in (".", "system", "system/generic", "driver", "driver/cpu/br28", "driver/cpu/br28/asm",
                "system/os", "btstack", "btstack/le"):
        args.extend(["-isystem", sdk / "include_lib" / sub])
    env = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"])

    def run(tool, *flags):
        return subprocess.check_output([tools / tool, *flags], cwd=sdk, env=env, text=True)

    asm = run("clang.exe", *args, "-std=gnu11", "-S", port / "byle/ble_gatt.c", "-o", "-")
    inspect(asm)
    link.require(not re.search(r"__sync_|__atomic_|\blockset\b", asm), "Unexpected GATT atomic helper")
    objects = []
    for unit in ("ble_gatt", "ble_rx", "time", "sync"):
        obj = unit + ".o"
        run("clang.exe", *args, "-std=gnu11", "-flto", "-c", port / f"byle/{unit}.c", "-o", obj)
        objects.append(obj)
    # Both images link all GATT objects. Only the enabled query may reach the ops.
    for enabled in (False, True):
        image = "gatt.o" if enabled else "unselected.o"
        run("clang.exe", *args, "-std=gnu11", "-flto", "-c", port / "byle/gpio.c",
            f"-DXIAOTAI_BYLE_BLE_PROVISION={int(enabled)}", "-o", "gpio.o")
        run("pi32v2-lto-wrapper.exe", "-r", "--plugin-opt=mcpu=r3", "--plugin-opt=-pi32v2-large-program=true",
            *objects, "gpio.o", "--start-group", "cpu/br28/liba/btstack.a", lib / "libc.a", lib / "libm.a",
            lib / "libcompiler-rt.a", "--end-group", "-o", image)
        try:
            check_calls(sdk / image, run("llvm-objdump.exe", "-d", image))
        except SystemExit as exc:
            if enabled or str(exc) != "Missing BLE call from xiaotai_chip_query":
                raise
            print("Unselected BLE query rejected.")
        else:
            link.require(enabled, "Unselected BLE query passed")
    symbols = run("llvm-nm.exe", "gatt.o")
    for name in ("byle_gatt_open", "byle_gatt_take", "byle_gatt_notify", "byle_gatt_close",
                 "att_server_init", "hci_event_callback_set", "att_server_notify"):
        link.require(re.search(rf" T {name}$", symbols, re.M), f"Missing {name} in partial link")
    print("BR28 GATT registration verified. Partial link only.")
    print("External references:", len(run("llvm-nm.exe", "-u", "gatt.o").splitlines()))


if __name__ == "__main__":
    link.require(os.getenv("BYLE_SDK_DIR"), "Set BYLE_SDK_DIR to the local SDK repository")
    with tempfile.TemporaryDirectory() as work:
        link.prepare(Path(os.environ["BYLE_SDK_DIR"]).resolve(strict=True), Path(work), gatt=True)
        check(Path(work), link.toolchain())
