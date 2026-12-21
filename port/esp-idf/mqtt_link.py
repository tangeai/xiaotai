# SPDX-License-Identifier: MIT
"""Reject an ELF unless the native rejection path links the audited objects."""
import re
import sys
from pathlib import Path

PORT = "esp-idf/xiaotai_port/libxiaotai_port.a(mqtt.c.obj)"
CLIENT = "esp-idf/espressif__mqtt/libespressif__mqtt.a(mqtt_client.c.obj)"
OUTBOX = "esp-idf/espressif__mqtt/lib/mqtt_outbox/libmqtt_outbox_lib.a(mqtt_outbox.c.obj)"


def verify(path):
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
        if not re.search(rf"^[ \t]+0x[0-9a-f]+[ \t]+{symbol}$", image, re.MULTILINE):
            raise SystemExit(f"missing MQTT address for {symbol}")
    print("MQTT link verified: native publish/enqueue and default outbox")


if __name__ == "__main__":
    verify(Path(sys.argv[1]))
