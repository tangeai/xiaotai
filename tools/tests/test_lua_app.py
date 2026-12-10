"""Replay source packages through the same bounded Lua core used by ESP-IDF."""
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from lua_app import pack, unpack, verify


class LuaAppTest(unittest.TestCase):
    def test_source_pack(self):
        data = pack("blocks", b"return function() end")
        verify(data, hashlib.sha256(data).hexdigest())
        with self.assertRaises(ValueError):
            verify(data, "0" * 64)
        for invalid in (b"\x1bLua", b"one\0two", b"", b"a" * 8193):
            with self.assertRaises(ValueError):
                pack("blocks", invalid)

    def test_bounded_compressed_source(self):
        source = b"-- repeated premise\n" * 250
        data = pack("aquarm", source, rtc=True)
        self.assertEqual(data[11], 3)
        self.assertEqual(unpack(data[12:]), source)
        verify(data, hashlib.sha256(data).hexdigest())
        damaged = data[:14] + b"\x80\x00\x00"
        with self.assertRaises(ValueError):
            verify(damaged, hashlib.sha256(damaged).hexdigest())

    def test_runtime(self):
        with tempfile.TemporaryDirectory() as temp:
            output = Path(temp)
            vendor = ROOT / "product/third_party/lua"
            sources = sorted(str(path) for path in vendor.glob("*.c"))
            exe = output / "lua-app"
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")),
                "-std=c11", "-O2", "-g", "-DLUAI_MAXCCALLS=24",
                "-I", str(ROOT / "product/include"), "-I", str(vendor),
                str(ROOT / "product/src/xiaotai_lua_app.c"), str(ROOT / "product/src/xiaotai_script_host.c"), *sources,
                str(ROOT / "product/tests/test_lua_app.c"), "-lm", "-o", str(exe),
            ], check=True)
            packages = []
            for name, app_id in (("blocks", "blocks"), ("aquarium", "aquarm")):
                path = output / f"{name}.luaapp"
                path.write_bytes(pack(app_id, (ROOT / f"product/lua_apps/{name}.lua").read_bytes(), rtc=name == "aquarium"))
                packages.append(path)
            subprocess.run([exe, *packages], check=True, timeout=20)


if __name__ == "__main__":
    unittest.main()
