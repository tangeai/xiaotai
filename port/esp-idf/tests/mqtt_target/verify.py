# SPDX-License-Identifier: MIT
"""Exercise the actual configure gate and check the linked ELF map."""
import argparse
import re
import subprocess
import tempfile
import sys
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

    link = gate.with_name("mqtt_link.py")
    subprocess.run([sys.executable, link, args.link_map], check=True)
    data = args.link_map.read_text()
    for symbol in ("outbox_get_size", "outbox_enqueue", "esp_mqtt_client_publish", "esp_mqtt_client_enqueue"):
        # Keep valid addresses and other symbols, substitute only the provider.
        altered = re.sub(rf"^{symbol}[ \t]+[^\n]+", f"{symbol} bad.a(other.c.obj)", data, flags=re.MULTILINE)
        bad = tmp / "wrong.map"
        bad.write_text(altered)
        result = subprocess.run([sys.executable, link, bad], capture_output=True, text=True)
        if not result.returncode or f"unverified MQTT link for {symbol}" not in result.stderr:
            raise SystemExit(f"provider check failed: {symbol}")
        print(symbol, "wrong provider rejected", result.returncode)

if not re.search(r"^xiaotai_mqtt_stop[ \t]+.*libxiaotai_port\.a\(mqtt_stop\.c\.obj\)$", data, re.MULTILINE):
    raise SystemExit("missing common stop implementation")
if not re.search(r"^[ \t]+0x[0-9a-f]+[ \t]+xiaotai_mqtt_stop$", data, re.MULTILINE):
    raise SystemExit("missing linked address for xiaotai_mqtt_stop")
