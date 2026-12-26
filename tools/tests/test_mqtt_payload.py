# SPDX-License-Identifier: MIT
"""Stock MQTT mailbox regressions for IDF profiles without external RAM."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from build_3_0 import IDF, PROFILES
from firmware.product_build import NO_EXTERNAL_RAM

PORT = IDF.parents[1] / "port"
OPTION = "CONFIG_XIAOTAI_PORT_MQTT_PAYLOAD_ON_DEMAND"


class MqttPayloadTests(unittest.TestCase):
    def test_only_internal_ram_profiles_request_on_demand_payloads(self):
        for target, profile in PROFILES.items():
            with self.subTest(target=target):
                defaults = (IDF / profile / "sdkconfig.defaults").read_text(encoding="utf-8")
                self.assertEqual(f"{OPTION}=y" in defaults.splitlines(), target in NO_EXTERNAL_RAM)
                extra = IDF / profile / "sdkconfig.tirtc"
                if extra.is_file():
                    self.assertNotIn(OPTION, extra.read_text(encoding="utf-8"))

    @unittest.skipUnless(shutil.which("cc") and sys.platform == "linux", "requires host C compiler")
    def test_receive_mailbox(self):
        # Replay the real stock dispatcher and mailbox without an IDF event loop.
        src = PORT / "esp-idf"
        mqtt = (src / "mqtt.c").read_text(encoding="utf-8")
        stock = (src / "mqtt_stock.inc").read_text(encoding="utf-8")
        receiver = (mqtt[mqtt.index("typedef struct mqtt_stock"):mqtt.index('#include "mqtt_stock.inc"')]
                    + stock[:stock.index("static portMUX_TYPE registry_lock")]
                    + stock[stock.index("static bool stock_event_copy"):stock.index("static void stock_join")])
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "receiver.inc").write_text(receiver, encoding="utf-8")
            for target in sorted(NO_EXTERNAL_RAM):
                with self.subTest(target=target):
                    defaults = (IDF / PROFILES[target] / "sdkconfig.defaults").read_text(encoding="utf-8")
                    options = [f"-D{OPTION}=1"] if f"{OPTION}=y" in defaults.splitlines() else []
                    exe = path / "payload"
                    subprocess.run(["cc", "-std=c11", "-pthread", "-fsanitize=address,undefined",
                                    "-fno-sanitize-recover=all", "-no-pie", *options, "-I", path,
                                    "-I", PORT / "include", "-I", PORT / "common", "-I", PORT / "host/include",
                                    src / "tests/mqtt_target/payload.c", "-o", exe], check=True)
                    subprocess.run([exe], cwd=tmp, check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
