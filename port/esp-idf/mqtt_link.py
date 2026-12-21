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


def audit_flags(flags):
    for flag in flags:
        if flag.startswith("@"):
            audit_flags(shlex.split(Path(flag[1:]).read_text()))
            continue
        if flag.startswith(("-flto", "-include", "-imacros", "-Wp,")) or flag in ("-D", "-U") or re.match(
                r"^-[DU](CONFIG_MQTT|MQTT|OUTBOX|esp_mqtt|outbox|__wrap|__real)", flag):
            raise SystemExit(f"unsupported MQTT compiler flag: {flag}")


def check_sources(root):
    component = Path((root/"mqtt_component.path").read_text().strip()).resolve()
    expected = {Path(f).name: component/f for f in (
        "mqtt_client.c", "lib/mqtt_outbox.c", "lib/mqtt_utils/mqtt_utils.c",
        "lib/mqtt_msg.c", "lib/platform_esp32_idf.c")}
    expected["mqtt.c"] = Path(__file__).resolve().with_name("mqtt.c")
    for entry in json.loads((root / "compile_commands.json").read_text()):
        source = Path(entry["file"])
        if source.name not in expected:
            continue
        if "espressif__mqtt" not in source.parts and source.parts[-3:] != ("port", "esp-idf", "mqtt.c"):
            continue
        if source.resolve() != expected[source.name] and source.name != "mqtt.c":
            raise SystemExit(f"unverified MQTT build path: {source}")
        cmd = shlex.split(entry["command"])
        audit_flags(cmd)
        del cmd[cmd.index("-o"):cmd.index("-o")+2]
        result = subprocess.run(cmd + ["-E", "-dM", "-H"], cwd=entry["directory"],
                                capture_output=True, text=True, check=True)
        if source.name in ("mqtt_client.c", "mqtt.c", "mqtt_outbox.c", "mqtt_msg.c"):
            macros = set(re.findall(r"^#define CONFIG_MQTT_(.*)$", result.stdout, re.M))
            if macros != {"PROTOCOL_311 1", "TRANSPORT_SSL 1", "TRANSPORT_WEBSOCKET 1",
                          "TRANSPORT_WEBSOCKET_SECURE 1"}:
                raise SystemExit(f"unexpected effective MQTT macros: {macros}")
        if source.name == "mqtt_client.c":
            for name in ("mqtt_client.h", "mqtt_msg.h", "mqtt_config.h", "mqtt_client_priv.h",
                         "mqtt_supported_features.h", "mqtt_outbox.h", "platform.h"):
                headers = [Path(line.split(" ", 1)[1]).resolve() for line in result.stderr.splitlines()
                           if line.startswith(".") and line.endswith("/" + name)]
                if not headers or any(h.parent not in (component/"include", component/"lib/include") for h in headers):
                    raise SystemExit(f"unverified MQTT include: {name}")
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
