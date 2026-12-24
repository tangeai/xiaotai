# SPDX-License-Identifier: MIT
"""Reject an ELF unless the native rejection path links the audited objects."""
import json
import re
import shlex
import subprocess
import sys
from pathlib import Path

PORT = "esp-idf/xiaotai_port/libxiaotai_port.a(mqtt.c.obj)"
CLIENT = "esp-idf/espressif__mqtt/libespressif__mqtt.a(mqtt_client.c.obj)"
OUTBOX = "esp-idf/espressif__mqtt/lib/mqtt_outbox/libmqtt_outbox_lib.a(mqtt_outbox.c.obj)"


def audit_flags(flags, cwd=Path.cwd()):
    machine = []
    for flag in flags:
        if flag.startswith("@"):
            machine.extend(audit_flags(shlex.split((cwd / flag[1:]).read_text()), cwd))
            continue
        if flag.startswith(("-flto", "-include", "-imacros", "-Wp,", "-fshort-enums",
                            "-fpack-struct", "-fshort-wchar", "-fplugin", "-malign-")) or flag in ("-D", "-U") or re.match(
                r"^-[DU](CONFIG_MQTT|MQTT|OUTBOX|esp_mqtt|outbox|__wrap|__real)", flag):
            raise SystemExit(f"unsupported MQTT compiler flag: {flag}")
        if flag.startswith("-m"):
            machine.append(flag)
    return tuple(machine)


# Every unit must use exactly the audited component headers, including the
# port (whose own common/mqtt_config.h has a different purpose).
PLATFORM = {"platform.h", "platform_esp32_idf.h"}
MSG = PLATFORM | {"mqtt_client.h", "mqtt_msg.h", "mqtt_config.h"}
CLIENT_HEADERS = MSG | {"mqtt_client_priv.h", "mqtt_outbox.h", "mqtt_supported_features.h"}
HEADERS = {
    "mqtt.c": CLIENT_HEADERS,
    "mqtt_client.c": CLIENT_HEADERS | {"mqtt_utils.h"},
    "mqtt_msg.c": MSG,
    "mqtt_outbox.c": PLATFORM | {"mqtt_config.h", "mqtt_outbox.h"},
    "mqtt_utils.c": {"mqtt_utils.h"},
    "platform_esp32_idf.c": PLATFORM,
}


def check_headers(source, component, includes, cwd):
    expected = HEADERS[source.name]
    seen = set()
    for line in includes.splitlines():
        if not re.match(r"^\.+ ", line):
            continue
        path = (cwd / line.split(" ", 1)[1]).resolve()
        name = path.name
        if source.name == "mqtt.c" and path == source.parents[1] / "common/mqtt_config.h":
            continue
        if name not in CLIENT_HEADERS | {"mqtt_utils.h"}:
            continue
        directory = "lib/include"
        if name in {"mqtt_client.h", "mqtt_supported_features.h"}:
            directory = "include"
        elif name == "mqtt_utils.h":
            directory = "lib/mqtt_utils/include"
        if path != component / directory / name:
            raise SystemExit(f"unverified MQTT include: {name} in {source.name}")
        seen.add(name)
    if seen != expected:
        raise SystemExit(f"unexpected MQTT headers in {source.name}: {seen ^ expected}")


def check_layout(cmd, source, cwd, layouts):
    # Compile (never execute) the actual translation unit with size markers
    # appended. GCC emits .size in bytes on both supported architectures.
    fields = {}
    if source.name in ("mqtt.c", "mqtt_client.c"):
        fields.update({
            "struct esp_mqtt_client": "transport_list transport config mqtt_state state reconnect_tick "
                                      "wait_timeout_ms run outbox status_bits api_lock task_handle",
            "mqtt_config_storage_t": "transport auto_reconnect scheme reconnect_timeout_ms",
            "mqtt_state_t": "pending_msg_id connection",
            "mqtt_client_state_t": "",
            "esp_mqtt_event_t": "event_id msg_id data data_len error_handle",
            "esp_mqtt_client_config_t": "network buffer outbox",
        })
    if "mqtt_msg.h" in HEADERS[source.name]:
        fields.update({"mqtt_connection_t": "outbound_message information", "esp_mqtt_topic_t": "filter qos"})
    if "mqtt_outbox.h" in HEADERS[source.name]:
        fields.update({"pending_state_t": "", "outbox_message_t": "data len msg_id msg_type remaining_len"})
    probes = ["sizeof(void *)", "sizeof(enum { XT_ENUM = 1 })", "_Alignof(unsigned long long)"]
    for typename, members in fields.items():
        probes.extend([f"sizeof({typename})", f"_Alignof({typename})"])
        for member in members.split():
            probes.extend([f"__builtin_offsetof({typename}, {member})", f"sizeof((({typename} *)0)->{member})"])
    code = f'#include "{source}"\n' + "".join(
        f"unsigned char xt_layout_{i}[1 + ({expr})];\n" for i, expr in enumerate(probes))
    args = [arg for arg in cmd if arg not in ("-c", str(source))]
    result = subprocess.run(args + ["-S", "-x", "c", "-", "-o", "-"], cwd=cwd, input=code,
                            text=True, stdout=subprocess.PIPE, check=True)
    sizes = re.findall(r"\.size\s+xt_layout_(\d+),\s*(\d+)", result.stdout)
    if len(sizes) != len(probes):
        raise SystemExit(f"unverified MQTT ABI: {source.name}")
    for index, size in sizes:
        expr, value = probes[int(index)], int(size) - 1
        if layouts.setdefault(expr, value) != value:
            raise SystemExit(f"MQTT ABI mismatch: {source.name} {expr}={value}")


def compile_argv(entry):
    if "arguments" in entry:
        return entry["arguments"].copy()
    command = entry["command"]
    if sys.platform != "win32":
        return shlex.split(command)

    # CMake emits native Windows paths. POSIX shlex consumes unquoted backslashes.
    import ctypes
    split = ctypes.WinDLL("shell32").CommandLineToArgvW
    split.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_int)]
    split.restype = ctypes.POINTER(ctypes.c_wchar_p)
    free = ctypes.WinDLL("kernel32").LocalFree
    free.argtypes = [ctypes.c_void_p]
    free.restype = ctypes.c_void_p
    count = ctypes.c_int()
    argv = split(command.lstrip(), ctypes.byref(count))
    if not argv:
        raise ctypes.WinError()
    try:
        return argv[:count.value]
    finally:
        free(argv)


def check_sources(root):
    layouts = {"sizeof(void *)": 4, "sizeof(enum { XT_ENUM = 1 })": 4, "sizeof(mqtt_client_state_t)": 4}
    compiler = None
    abi = None
    component = Path((root/"mqtt_component.path").read_text().strip()).resolve()
    expected = {Path(f).name: component/f for f in (
        "mqtt_client.c", "lib/mqtt_outbox.c", "lib/mqtt_utils/mqtt_utils.c",
        "lib/mqtt_msg.c", "lib/platform_esp32_idf.c")}
    expected["mqtt.c"] = Path((root / "mqtt_port.path").read_text().strip()).resolve()
    for entry in json.loads((root / "compile_commands.json").read_text()):
        source = Path(entry["file"])
        if source.name not in expected:
            continue
        if "espressif__mqtt" not in source.parts and source.parts[-3:] != ("port", "esp-idf", "mqtt.c"):
            continue
        if source.resolve() != expected[source.name]:
            raise SystemExit(f"unverified MQTT build path: {source}")
        cmd = compile_argv(entry)
        cwd = Path(entry["directory"])
        machine = audit_flags(cmd, cwd)
        if compiler and compiler != cmd[0]:
            raise SystemExit("different MQTT compilers")
        compiler = cmd[0]
        del cmd[cmd.index("-o"):cmd.index("-o")+2]
        result = subprocess.run(cmd + ["-E", "-dM", "-H"], cwd=entry["directory"],
                                capture_output=True, text=True, check=True)
        effective = frozenset(re.findall(
            r"^#define (__(?:riscv_float_abi_\w+|riscv_xlen|XTENSA_(?:WINDOWED_ABI__|CALL0_ABI__|EL__|EB__)|SIZEOF_POINTER__|BYTE_ORDER__) .*)$",
            result.stdout, re.M))
        if not effective or (abi is not None and abi != (machine, effective)):
            raise SystemExit(f"MQTT machine ABI mismatch: {source.name}")
        abi = machine, effective
        if source.name in ("mqtt_client.c", "mqtt.c", "mqtt_outbox.c", "mqtt_msg.c"):
            macros = set(re.findall(r"^#define CONFIG_MQTT_(.*)$", result.stdout, re.M))
            if macros != {"PROTOCOL_311 1", "TRANSPORT_SSL 1", "TRANSPORT_WEBSOCKET 1",
                          "TRANSPORT_WEBSOCKET_SECURE 1"}:
                raise SystemExit(f"unexpected effective MQTT macros: {macros}")
        check_headers(source, component, result.stderr, cwd)
        check_layout(cmd, source, cwd, layouts)
        del expected[source.name]
    if expected:
        raise SystemExit(f"missing MQTT compilation units: {expected}")


def check_calls(code, addresses):
    edges = {
        "esp_mqtt_client_publish": ("stock_publish", "xiaotai_mqtt_publish"),
        "esp_mqtt_client_enqueue": ("stock_publish", "xiaotai_mqtt_publish"),
        "outbox_enqueue": ("mqtt_enqueue",),
        "outbox_delete_all_items": ("esp_mqtt_task",),
        "__wrap_outbox_delete_expired": ("esp_mqtt_task", "mqtt_delete_expired_messages"),
        "outbox_delete_expired": ("__wrap_outbox_delete_expired",),
    }
    required = set(edges) | {"esp_mqtt_client_publish:size", "esp_mqtt_client_enqueue:size"}
    chain = set()
    caller = None
    for line in code.splitlines():
        if line.endswith(">:"):
            caller = line.split("<")[-1][:-2]
        if not line.endswith(">"):
            continue
        match = re.search(r"\s(?:call8|jal|j)\s+([0-9a-f]+) <(\w+)>$", line)
        if not match:
            continue
        target, name = match.groups()
        chain.add((caller, name))
        if name not in addresses:
            continue
        if int(target, 16) != addresses[name]:
            raise SystemExit(f"wrong ELF target: {name}")
        if name == "outbox_get_size":
            required.discard(f"{caller}:size")
        elif caller in edges[name]:
            required.discard(name)
        elif name == "outbox_delete_expired":
            raise SystemExit("expiry wrapper bypassed")
    for caller, mid, target in (
            ("esp_mqtt_task", "mqtt_delete_expired_messages", "__wrap_outbox_delete_expired"),
            ("xiaotai_mqtt_publish", "stock_publish", "esp_mqtt_client_publish"),
            ("xiaotai_mqtt_publish", "stock_publish", "esp_mqtt_client_enqueue")):
        if (caller, target) not in chain and not {(caller, mid), (mid, target)} <= chain:
            raise SystemExit(f"broken MQTT call path to {target}")
    for caller in ("esp_mqtt_client_publish", "esp_mqtt_client_enqueue"):
        if (caller, "mqtt_client_enqueue_publish") not in chain:
            raise SystemExit(f"wrong enqueue target in {caller}")
    if ("mqtt_client_enqueue_publish", "mqtt_enqueue") not in chain:
        raise SystemExit("missing MQTT enqueue path")
    if required:
        raise SystemExit(f"missing direct MQTT calls: {required}")


def check_elf(path, addresses):
    root = path.parent
    check_sources(root)
    tool = re.search(r"^CMAKE_OBJDUMP:FILEPATH=(.+)$", (root/"CMakeCache.txt").read_text(), re.M)[1]
    elf = path.with_suffix(".elf")
    def dump(option):
        return subprocess.check_output([tool, option, elf], text=True)
    sections = dump("-h")
    if not re.search(r"file format elf32-(?:littleriscv|xtensa-le)", sections):
        raise SystemExit("unsupported MQTT architecture")
    regions = [(int(start, 16), int(size, 16)) for size, start in re.findall(
        r"^\s*\d+\s+\S+\s+([0-9a-f]+)\s+([0-9a-f]+).*\n.*ALLOC, LOAD,.*CODE", sections, re.M)]
    symbols = dump("-t")
    for name, address in addresses.items():
        if not any(start <= address < start + size for start, size in regions) or not re.search(
                rf"^{address:08x}\s+g\s+F\s+\S+\s+[0-9a-f]+\s+{name}$", symbols, re.M):
            raise SystemExit(f"missing executable MQTT symbol: {name}")
    check_calls(disassembly(tool, elf), addresses)


def disassembly(tool, elf):
    code = subprocess.check_output([tool, "-d", elf], text=True)
    # Xtensa alignment fill after the initial jump can desynchronise a
    # linear disassembler. Decode the task loop from its actual back edge
    # if that branch destination was not an instruction boundary.
    if "elf32-xtensa-le" in code:
        task = code.split("<esp_mqtt_task>:", 1)[1].split("\n\n", 1)[0]
        for pc, target in re.findall(
                r"^([0-9a-f]+):.*\bbnez(?:\.n)?\s+a\d+, ([0-9a-f]+) <esp_mqtt_task\+0x[0-9a-f]+>", task, re.M):
            start = int(target, 16)
            if start >= int(pc, 16) or f"\n{target}:" in task:
                continue
            block = subprocess.check_output([tool, "-d", f"--start-address={start}",
                                             f"--stop-address={int(pc, 16)}", elf], text=True)
            label = re.search(rf"^{target} <esp_mqtt_task\+0x[0-9a-f]+>:", block, re.M)
            if not label:
                raise SystemExit("unverified Xtensa MQTT loop")
            code += f"\n{target} <esp_mqtt_task>:" + block[label.end():]
    return code


def verify(path):
    addresses = {}
    image, marker, references = path.read_text().partition("Cross Reference Table")
    if not marker:
        raise SystemExit("MQTT requires the final GNU ld cross-reference table")
    for symbol, provider, caller in (
        ("esp_mqtt_client_publish", CLIENT, PORT),
        ("esp_mqtt_client_enqueue", CLIENT, PORT),
        ("outbox_get_size", OUTBOX, CLIENT),
        ("outbox_enqueue", OUTBOX, CLIENT),
        ("outbox_delete_all_items", OUTBOX, CLIENT),
        ("outbox_delete_expired", OUTBOX, PORT),
        ("__wrap_outbox_delete_expired", PORT, CLIENT),
    ):
        entries = re.findall(rf"^{symbol}[ \t]+([^\n]+)((?:\n[ \t]+[^\n]+)*)", references, re.MULTILINE)
        if len(entries) != 1 or entries[0][0] != provider or caller not in entries[0][1].split():
            raise SystemExit(f"unverified MQTT link for {symbol}: expected {caller} -> {provider}")
        matches = re.findall(rf"^\s*0x([0-9a-f]+)\s+{symbol}$", image, re.M)
        if len(matches) != 1 or not int(matches[0], 16):
            raise SystemExit(f"missing MQTT address for {symbol}")
        addresses[symbol] = int(matches[0], 16)
        if not re.search(rf"^\s*\.text\.{symbol}\s+0x{matches[0]}\s+0x[0-9a-f]+\s+{re.escape(provider)}$", image, re.M):
            raise SystemExit(f"wrong loaded object: {symbol}")
    check_elf(path, addresses)
    print("MQTT link verified: native publish/enqueue and default outbox")


if __name__ == "__main__":
    verify(Path(sys.argv[1]))
