# SPDX-License-Identifier: MIT
"""Link and inspect the BR28 startup ELF. No vendor make or download targets."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tarfile
import tempfile

APP = Path(__file__).resolve().parent
ROOT = APP.parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import generate_3_0_config as gen  # noqa: E402

BOARD = ROOT / "boards/byle/ace86s-baseboard-v3/board.json"
PRODUCT = ROOT / gen.board_registry.BYLE_PRODUCT
PIN = json.loads((ROOT / "third_party/byle-sdk.pin").read_text(encoding="utf-8"))
SDK_LIBS = ("cpu", "system", "btctrler")
SDK_UNITS = (
    "cpu/br28/setup", "cpu/br28/adc_api", "cpu/br28/charge", "cpu/br28/power/power_app",
    "cpu/br28/spi", "apps/common/update/update", "apps/watch/common/user_cfg",
    *(f"apps/watch/log_config/lib_{name}_config"
      for name in ("system", "driver", "update", "btctrler", "btstack")),
)
PORT_UNITS = ("byle/log", "byle/time", "byle/mem", "byle/task", "byle/sync", "byle/ble_rx",
              "byle/uart_tx", "common/log_gate")


def require(ok, message):
    if not ok:
        raise SystemExit(message)


def verify(path, digest):
    with path.open("rb") as stream:
        require(hashlib.file_digest(stream, "sha256").hexdigest() == digest,
                f"SHA-256 mismatch: {path.name}")


def prepare(repo, scratch, *, gatt=False):
    # Ignore local edits, untracked SDK outputs and host newline conversion.
    archive = scratch / "sdk.tar"
    git_env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    git_env.update(GIT_NO_REPLACE_OBJECTS="1", GIT_NO_LAZY_FETCH="1")
    subprocess.run(["git", "-C", repo, "-c", "core.autocrlf=false", "-c", "tar.umask=0002",
                    "archive", "--format=tar", "-o", archive, PIN["commit"]], env=git_env, check=True)
    verify(archive, PIN["archive_sha256"])
    files = {"Makefile", "build/Makefile.mk", "build/include_dir.mk"}
    files.update(f"{name}.c" for name in (*SDK_UNITS, "cpu/br28/sdk_used_list", "cpu/br28/sdk_ld"))
    files.update(f"cpu/br28/liba/{name}.a" for name in SDK_LIBS)
    if gatt:
        files.add("cpu/br28/liba/btstack.a")
    with tarfile.open(archive, "r:") as tar:
        for member in tar:
            if member.name in files or member.name.endswith((".h", ".ld", ".inc")):
                require(member.isfile(), f"Unexpected SDK member: {member.name}")
                tar.extract(member, scratch, filter="data")
    archive.unlink()


def flags(path, name):
    # Read only the pinned literal flag lists. Never execute Makefile recipes.
    make = path.read_text(encoding="utf-8").replace("\\\n", " ")
    return re.search(rf"^{name} := (.*)$", make, re.M)[1].split()


def verify_readers(tools):
    verify(tools / "llvm-nm.exe", "12eb85d0d2f890e7ee425ed50646910fd344ae311d4f7b9e9848594f74fcf519")
    verify(tools / "llvm-objdump.exe", "d5504ba6a1a242f4b1f352ab005e444c818bb14353e0d603e34c08742688ffe1")


def toolchain():
    require(os.getenv("BYLE_PI32_DIR"), "Set BYLE_PI32_DIR to the installed pi32 directory")
    return Path(os.environ["BYLE_PI32_DIR"]).resolve(strict=True)


def verify_toolchain(tc):
    tools = tc / "bin"
    lib = tc / "pi32v2-lib/r3-large"
    verify(tools / "clang.exe", "08499e083b797f6652122a1e76bac7195bc112e74073525c1cb0e12f68929ec6")
    verify(tools / "pi32v2-lto-wrapper.exe", "ff78492bbc19f0f2a1751319e332fdcba43a368319685d58da6c5e15e16f9bb7")
    verify(tools / "pi32v2-ld.exe", "3ebf2459513df420e9ef62f226e2c75ca2ec2d572b6665f1fc7126594fc67e44")
    verify(tools / "LLVMgold.dll", "f8bd47bcda472a8c3dd659df36a8d72de1ab96c8befa9a9121f95f598339836f")
    verify_readers(tools)
    verify(lib / "libc.a", "9421760d0e9e8fdc283d8a2bbb9754aa3a846cafe98974b91d14b30f4d2a23a3")
    verify(lib / "libm.a", "96bc6239ab76d5f7186781bc5612534c05dc1b49a2bb4ec4b1c2a160447d3816")
    verify(lib / "libcompiler-rt.a", "d91de93147d28e47deb9537c7b7b8d9d01ce7d1640eee955e2ae344d7107a6b0")
    return tools, lib


def link(sdk, tc, out):
    tools, lib = verify_toolchain(tc)
    env = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"])
    cc = tools / "clang.exe"
    vendor = flags(sdk / "Makefile", "export CFLAGS") + flags(sdk / "Makefile", "export DEFINES")
    config = ["-I", tc / "pi32v2-include", "-include", APP / "profile.h"]
    includes = ["-I" + (ROOT / "port" / name).as_posix() for name in ("include", "byle/include", "common")]
    sdk_flags = [*vendor, *config, "@build/include_dir.mk"]
    strict = ["-Wall", "-Wextra", "-Werror", *includes]
    dirs = (sdk / "build/include_dir.mk").read_text(encoding="utf-8").split()
    entry_flags = [arg for arg in vendor if arg not in ("-w", "-Wundef")]
    entry_flags += ["-I", out / "generated", *config, *("-isystem" + d[2:] for d in dirs if d.startswith("-I")), *strict]
    port_flags = ["-target", "pi32v2", "-mcpu=r3", "-integrated-as", "-std=gnu11", "-Oz", "-flto",
                  "-mllvm", "-pi32v2-large-program=true", "-DCONFIG_CPU_BR28", "-DCONFIG_UCOS_ENABLE",
                  '-DXIAOTAI_PORT_ATOMIC_HEADER="xiaotai_atomic_port.h"', *strict,
                  "-isystem", tc / "pi32v2-include"]
    for folder in (".", "system", "system/generic", "driver", "driver/cpu/br28",
                   "driver/cpu/br28/asm", "system/os"):
        port_flags.extend(["-isystem", sdk / "include_lib" / folder])

    for source, target in (("sdk_ld.c", "sdk.ld"), ("sdk_used_list.c", "sdk.used")):
        subprocess.run([cc, *sdk_flags, "-D__LD__", "-E", "-P", "cpu/br28/" + source,
                        "-o", out / target], cwd=sdk, env=env, check=True)
    require((out / "sdk.used").read_text(encoding="utf-8").split() == ["sdfile_vfs_ops"], "Unexpected SDK roots")

    objects = []
    for group, base, units, opts in (("sdk", sdk, SDK_UNITS, sdk_flags),
                                     ("port", ROOT / "port", PORT_UNITS, port_flags),
                                     ("app", APP, ("main/main",), entry_flags)):
        for unit in units:
            obj = sdk / "objects" / group / (unit + ".o")
            obj.parent.mkdir(parents=True, exist_ok=True)
            subprocess.run([cc, *opts, "-c", base / (unit + ".c"), "-o", obj],
                           cwd=sdk, env=env, check=True)
            objects.append(obj)

    ld = flags(sdk / "build/Makefile.mk", "LFLAGS")
    ld = [arg for arg in ld if not arg.startswith(("-T", "-M", "--plugin-opt=-used-symbol-file",
                                                  "--plugin-opt=save-temps"))]
    libs = [sdk / f"cpu/br28/liba/{name}.a" for name in SDK_LIBS]
    subprocess.run([tools / "pi32v2-lto-wrapper.exe", "-o", "boot.elf", *objects, *ld,
                    "--plugin-opt=-used-symbol-file=sdk.used", "-Tsdk.ld", "-M=boot.map",
                    "--start-group", *libs, lib / "libm.a", lib / "libc.a", lib / "libcompiler-rt.a",
                    "--end-group"], cwd=out, env=env, check=True)


def sdk_task_budget(image, symbols, values):
    # In this BR28 link the table and its strings live in the flash-backed
    # PT_LOAD. Use its file offset, never the CPU address as a file offset.
    phoff, = struct.unpack_from("<I", image, 28)
    stride, count = struct.unpack_from("<HH", image, 42)
    require(stride == 32 and phoff + count * stride <= len(image), "Invalid ELF program headers")
    base = values["text_begin"]
    segments = []
    for i in range(count):
        kind, offset, addr, _, size = struct.unpack_from("<5I", image, phoff + i * stride)
        if kind == 1 and addr == base:
            require(size == values["text_size"] and offset + size <= len(image), "Invalid SDK text size")
            segments.append(image[offset:offset + size])
    require(len(segments) == 1, "Expected one SDK text segment")
    text = segments[0]

    # system/task.h: pointer, priority, core, stack words, queue bytes, padding.
    # Bound the walk by the actual symbol: zeros after a missing sentinel do not count.
    row = struct.Struct("<IBBHH2x")
    names = ("app_core", "sys_event", "systimer")
    table = re.findall(r"^([0-9a-f]+) ([0-9a-f]+) [tT] task_info_table$", symbols, re.M)
    require(len(table) == 1, "Invalid SDK task table symbol")
    start, size = (int(field, 16) for field in table[0])
    pos = start - base
    require(size == (len(names) + 1) * row.size and start % 4 == 0
            and 0 <= pos <= len(text) - size,
            "Invalid SDK task table bounds")
    tasks = {}
    for i in range(len(names)):
        ptr, _, _, words, queue = row.unpack_from(text, pos + i * row.size)
        require(base <= ptr < base + len(text), "Invalid SDK task name pointer")
        name = next((n for n in names if text.startswith(n.encode() + b"\0", ptr - base)), None)
        require(name and name not in tasks, "Invalid SDK task name or duplicate")
        # pvPortVMallocStack counts 128-byte pages; the queue uses whole words.
        require(words and words * 4 % 128 == 0, f"Invalid SDK task stack for {name}")
        require(queue % 4 == 0 and (name != "app_core" or queue > 0),
                f"Invalid SDK task queue for {name}")
        tasks[name] = {"stack_bytes": words * 4, "queue_bytes": queue}
    require(row.unpack_from(text, pos + size - row.size)[0] == 0, "Invalid SDK task terminator")
    return tasks


def inspect_elf(tools, out):
    elf = out / "boot.elf"
    nm = tools / "llvm-nm.exe"
    require(not subprocess.check_output([nm, "-u", elf]).strip(), "Unresolved symbols")
    symbols = subprocess.check_output([nm, "-n", elf], text=True)
    values = {k: int(v, 16) for v, k in re.findall(r"^([0-9a-f]+) \w (\S+)$", symbols, re.M)}
    image = elf.read_bytes()
    header = image[:28]
    require(len(image) >= 52 and header[:6] == b"\x7fELF\x01\x01" and struct.unpack_from("<HH", header, 16) == (2, 0xf1)
            and struct.unpack_from("<I", header, 24)[0] == values["_start"] == values["CODE_BEG"],
            "Not a BR28 executable at the SDK entry")
    tasks = sdk_task_budget(image, subprocess.check_output([nm, "-S", elf], text=True), values)
    asm = subprocess.check_output([tools / "llvm-objdump.exe", "-d", elf], text=True)
    # The SDK supplies weak defaults. An ELF with a missing app_main can still link.
    require({"__initcall_sdfile_init", "sdfile_vfs_ops", "__initcall_sys_event_init",
             "__initcall_syscfg_tools_init", "__initcall_check_otp_data", "__initcall_sdk_meky_check",
             "cpu1_main", "update_result_get"} <= values.keys(), "Missing SDK startup")
    for caller, targets in (("text_begin", ("main",)),
                            ("main", ("os_init", "sys_timer_init", "app_task_handler", "task_create", "os_start")),
                            ("app_task_handler", ("app_task_init",)), ("app_task_init", ("app_main",)),
                            # LTO inlines time and log setup. First sample, then pass the
                            # callback to the timer before creating either worker.
                            ("app_main", ("sample_time", "sample_time", "usr_timer_add",
                                          "reap", "output_task", "byle_ble_rx_check",
                                          "byle_uart_tx_check", "byle_log_write")),
                            ("sample_time", ("xiaotai_time_us",))):
        _, label, rest = asm.partition("\n" + caller + ":\n")
        body = rest.split("\n\n", 1)[0]
        refs = re.findall(r"<(\w+) :", body)
        require(label and caller in values and tuple(n for n in refs if n in targets) == targets,
                f"Unexpected startup path at {caller}")
    # A retained function pointer also produces a reference. Require direct
    # calls to both diagnostics and their queue operations in the LTO image.
    for caller, expected in (("app_main", ("byle_ble_rx_check", "byle_uart_tx_check")),
                             ("byle_uart_tx_check", ("cbuf_init", "tx_check_frames")),
                             ("tx_check_frames", ("cbuf_write",) * 4 +
                              ("byle_tx_read", "byle_tx_finish", "byle_tx_read",
                               "byle_tx_read", "byle_tx_finish")),
                             ("byle_tx_read", ("cbuf_get_data_len", "cbuf_read")),
                             ("byle_ble_rx_check", ("byle_ble_rx_feed", "byle_ble_rx_feed",
                                                    "byle_ble_rx_take", "byle_ble_rx_take"))):
        _, label, rest = asm.partition("\n" + caller + ":\n")
        calls = re.findall(r"\bcall\s+-?\d+\s+<(\w+) : ([0-9a-f]+) >", rest.split("\n\n", 1)[0])
        actual = tuple(n for n, address in calls if n in expected and values.get(n) == int(address, 16))
        require(label and caller in values and actual == expected, f"Unexpected startup path at {caller}")
    sizes = {k[7:-5]: v for k, v in values.items() if k.startswith("report_") and k.endswith("_size")}
    sizes["static_span"] = values["HEAP_BEGIN"] - values["RAM_LIMIT_L"]
    sizes["reserved_top"] = values["RAM_LIMIT_H"] - values["HEAP_END"]
    require(sizes["heap"] == values["HEAP_END"] - values["HEAP_BEGIN"] >= 0x8000
            and values["RAM_LIMIT_L"] < values["HEAP_BEGIN"] and sizes["reserved_top"] >= 0,
            "Invalid SDK heap bounds")
    for cpu in ("cpu0", "cpu1"):
        sizes[cpu + "_irq"] = values[f"_{cpu}_sstack_end"] - values[f"_{cpu}_sstack_begin"]
    require(min(sizes["cpu0_irq"], sizes["cpu1_irq"]) > 0 and
            sizes["cpu0_irq"] + sizes["cpu1_irq"] == sizes["irq_stack"] and
            values["_cpu0_sstack_end"] == values["_cpu1_sstack_begin"], "IRQ stack mismatch")
    (out / "boot.nm").write_text(symbols, encoding="utf-8")
    (out / "boot.asm").write_text(asm, encoding="utf-8")
    report = {"sdk": PIN["commit"], "entry": hex(values["_start"]), "link_bytes": sizes,
              "sdk_tasks": tasks,
              "sha256": {file.name: hashlib.sha256(file.read_bytes()).hexdigest()
                         for file in (elf, out / "boot.map", out / "sdk.ld", out / "sdk.used")}}
    result = json.dumps(report, indent=2) + "\n"
    (out / "budget.json").write_text(result, encoding="utf-8")
    return result


def build(repo, tc, out, *, board=BOARD, product=PRODUCT):
    require(board.resolve() == BOARD.resolve(), "Expected the registered BR28 board")
    require(os.getenv("XIAOTAI_BUILD_PROFILE") != "release", "Diagnostic link only")
    # Publish one complete directory. A link with a bad entry can still leave an ELF.
    out = Path(os.path.abspath(out))
    require(not os.path.lexists(out), f"Output already exists: {out}")
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as temp:
        stage = Path(temp) / "artifacts"
        stage.mkdir()
        try:
            drift = gen.run(gen.ROOT, board, product, stage / "generated", False)
        except gen.ConfigError as exc:
            raise SystemExit(str(exc)) from None
        require(not drift, "; ".join(drift))
        with tempfile.TemporaryDirectory(dir=temp) as scratch:
            sdk = Path(scratch)
            prepare(repo, sdk)
            link(sdk, tc, stage)
        result = inspect_elf(tc / "bin", stage)
        require(not os.path.lexists(out), f"Output already exists: {out}")
        stage.rename(out)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", type=Path, default=BOARD)
    parser.add_argument("--product", type=Path, default=PRODUCT)
    parser.add_argument("--sdk", type=Path, default=os.getenv("BYLE_SDK_DIR"), help="local SDK Git repository")
    parser.add_argument("--out", required=True, type=Path, help="new output directory")
    args = parser.parse_args()
    if not args.sdk:
        parser.error("Pass --sdk or set BYLE_SDK_DIR to the local SDK Git repository")
    print(build(args.sdk, toolchain(), args.out, board=args.board, product=args.product))
