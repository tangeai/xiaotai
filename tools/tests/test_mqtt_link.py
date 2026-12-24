# SPDX-License-Identifier: MIT
"""Host regressions for replaying the native MQTT compilation database."""
import importlib.util
import json
import shlex
import subprocess
import sys
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

script = Path(__file__).resolve().parents[2] / "port/esp-idf/mqtt_link.py"
spec = importlib.util.spec_from_file_location("mqtt_link", script)
link = importlib.util.module_from_spec(spec)
spec.loader.exec_module(link)


class CompileCommandTests(unittest.TestCase):
    def test_arguments_take_precedence_and_are_not_mutated(self):
        entry = {"arguments": ["ccache", "gcc", "-o", "out file.o"], "command": "unused"}
        cmd = link.compile_argv(entry)
        self.assertEqual(cmd, entry["arguments"])
        del cmd[-2:]
        self.assertEqual(len(entry["arguments"]), 4)

    def test_native_command(self):
        if sys.platform == "win32":
            command = (r'C:\Espressif\bin\gcc.exe -DIDF_VER=\"v6.1.0\" '
                       r'-o esp-idf\mqtt\client.obj -c "C:\src tree\mqtt_client.c"')
            expected = [r"C:\Espressif\bin\gcc.exe", '-DIDF_VER="v6.1.0"', "-o",
                        r"esp-idf\mqtt\client.obj", "-c", r"C:\src tree\mqtt_client.c"]
        else:
            command = r"""/opt/gcc -DIDF_VER=\"v6.1.0\" -o build/out\ file.o -c 'src tree/mqtt_client.c'"""
            expected = ["/opt/gcc", '-DIDF_VER="v6.1.0"', "-o", "build/out file.o",
                        "-c", "src tree/mqtt_client.c"]
        self.assertEqual(link.compile_argv({"command": command}), expected)

    def test_quoted_launcher_and_flags(self):
        args = [r"C:\build tools\ccache.exe", r"C:\gcc\bin\gcc.exe", "-Iinc dir\\",
                '-DNAME="quoted value"', "-DMQTT_DISABLE_API_LOCKS=1"]
        command = subprocess.list2cmdline(args) if sys.platform == "win32" else shlex.join(args)
        cmd = link.compile_argv({"command": command})
        self.assertEqual(cmd, args)
        with self.assertRaisesRegex(SystemExit, "unsupported MQTT compiler flag"):
            link.audit_flags(cmd)

    def test_missing_compiler(self):
        root = Path(__file__).resolve().parent
        component = root / "espressif__mqtt"
        source = component / "mqtt_client.c"
        missing = root / "missing compiler.exe"
        entry = {"directory": str(root), "file": str(source),
                 "command": f'"{missing}" -o client.o -c "{source}"'}
        with patch.object(Path, "read_text", side_effect=[str(component), "mqtt.c", json.dumps([entry])]):
            with self.assertRaises(FileNotFoundError):
                link.check_sources(root)

    def test_missing_publish(self):
        path = Mock()
        path.read_text.return_value = (f"Cross Reference Table\nesp_mqtt_client_publish {link.CLIENT}\n"
                                       f"    {link.PORT}\n")
        with self.assertRaisesRegex(SystemExit, "missing MQTT address for esp_mqtt_client_publish"):
            link.verify(path)


if __name__ == "__main__":
    unittest.main()
