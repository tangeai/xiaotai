# SPDX-License-Identifier: MIT
"""Exercise the actual configure gate and check the linked ELF map."""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("component", type=Path)
parser.add_argument("link_map", type=Path)
args = parser.parse_args()
gate = Path(__file__).resolve().parents[2] / "mqtt_gate.cmake"
with tempfile.TemporaryDirectory() as temporary:
    tmp = Path(temporary)
    script = tmp / "gate.cmake"
    script.write_text(f'include("{gate.as_posix()}")\nmqtt_verify("${{component}}")\n')

    def check(directory, option="", expected=""):
        command = ["cmake", f"-Dcomponent={directory.resolve()}"]
        if option:
            command.append(f"-DCONFIG_MQTT_{option}=ON")
        result = subprocess.run(command + ["-P", str(script)], text=True, capture_output=True)
        print(option or expected or "stock", result.returncode)
        if expected or option:
            if not result.returncode or (expected or f"Unsupported CONFIG_MQTT_{option}") not in result.stderr:
                raise SystemExit(result.stderr or "gate accepted invalid inputs")
        elif result.returncode:
            raise SystemExit(result.stderr)

    check(args.component)
    for name in ("CUSTOM_OUTBOX", "DISABLE_API_LOCKS", "SKIP_PUBLISH_IF_DISCONNECTED",
                 "REPORT_DELETED_MESSAGES", "USE_CUSTOM_CONFIG", "PROTOCOL_5",
                 "TASK_STACK_ON_EXTERNAL_MEMORY", "OUTBOX_DATA_ON_EXTERNAL_MEMORY"):
        check(args.component, name)
    (tmp / "idf_component.yml").write_text("version: 1.1.1\n")
    check(tmp, expected="MQTT requires resolved")
    (tmp / "idf_component.yml").write_text("version: 1.1.0\n")
    (tmp / "mqtt_client.c").write_text("/* test fixture */\n")
    check(tmp, expected="Unexpected MQTT source")

data = args.link_map.read_text()
for symbol, source in {
    "outbox_enqueue": "libmqtt_outbox_lib.a(mqtt_outbox.c.obj)",
    "outbox_delete_all_items": "libmqtt_outbox_lib.a(mqtt_outbox.c.obj)",
    "outbox_delete_expired": "libmqtt_outbox_lib.a(mqtt_outbox.c.obj)",
    "__wrap_outbox_delete_expired": "libxiaotai_port.a(mqtt.c.obj)",
    "esp_mqtt_client_stop": "libespressif__mqtt.a(mqtt_client.c.obj)",
    "xiaotai_mqtt_stop": "libxiaotai_port.a(mqtt_stop.c.obj)",
}.items():
    if not re.search(rf"^{symbol}[ \t]+.*{re.escape(source)}$", data, re.MULTILINE):
        raise SystemExit(f"unverified {symbol} provider")
    if not re.search(rf"^\s*0x[0-9a-f]+\s+{symbol}$", data, re.MULTILINE):
        raise SystemExit(f"missing linked address for {symbol}")
    print(symbol, source)

if not re.search(r"^__wrap_outbox_delete_expired .*\n +.*libespressif__mqtt\.a\(mqtt_client\.c\.obj\)$",
                 data, re.MULTILINE):
    raise SystemExit("native task does not call the expiry wrapper")
