#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile the terminal assembly against the real framework and its host port."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

from firmware import board_registry
from firmware.openkit import PORTS, select
from firmware.terminal_config import headers

TEST = "tools/tests/openkit"
TRANSPORT = "net/rtc/tirtc"
MEDIA = "core/media/terminal"
PORT_TEST = "port/openkit/tests"
PORT_INC = [PORT_TEST + "/mock", "port/openkit/include", "port/include", "port/common"]


def units(directory, *modules):
    return [directory + "/" + name + ".c" for name in modules]


def compile_run(dest, name, includes, sources, flags=(), libraries=()):
    output = dest / name
    command = ["cc", "-std=gnu11", "-O1", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
               "-pthread", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
               *flags, *["-I" + str(folder) for folder in includes],
               *sources, *libraries, "-o", str(output)]
    subprocess.run(command, check=True, cwd=ROOT, timeout=120)
    subprocess.run([str(output)], check=True, cwd=dest, timeout=30)


class NativeTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.out = Path(temporary.name)

    def test_storage_diagnostics_keep_only_relative_source_paths(self):
        # Exercise both PM Pro targets with the real per-object build rule.
        kit = self.out / "xt3"
        kit.mkdir()
        (kit / "openkit.mk").write_bytes((ROOT / "firmware/openkit/app/openkit.mk").read_bytes())
        (kit / "sources.mk").touch()
        src = self.out / "product/storage"
        src.mkdir(parents=True)
        (src / "tirtc_lfs.c").write_text('#include "lfs.c"\n', encoding="ascii")
        (src / "lfs.c").write_text("__FILE__\n", encoding="ascii")
        rules = """TOP := $(CURDIR)
BUILDDIR := $(TOP)/output
XT_ROOT := xt3
CUSTOM_COBJSTEMP := product/storage/tirtc_lfs.o
include xt3/openkit.mk
check: $(BUILDDIR)/product/storage/tirtc_lfs.o
$(BUILDDIR)/%.o: $(TOP)/%.c
\t@$(CC) $(CFLAGS) -E -P $<
"""
        for installer in ("n", "y"):
            result = subprocess.run(["make", "-s", "-f", "-", "check", "TIRTC_ASSET_INSTALLER=" + installer],
                                    cwd=self.out, input=rules, text=True, check=True, capture_output=True,
                                    timeout=30)
            self.assertEqual(result.stdout.strip(), '"product/storage/lfs.c"')

    def test_file_commit(self):
        compile_run(self.out, "file", PORT_INC, ["port/openkit/kv.c"] + units(PORT_TEST, "fs", "kv_test"))

    def test_os(self):
        compile_run(self.out, "os", PORT_INC, ["port/openkit/os.c"] + units(PORT_TEST, "os_host", "os_test"))

    def test_input_pads(self):
        compile_run(self.out, "pads", PORT_INC,
                    ["port/openkit/input_pads.c", PORT_TEST + "/pads_test.c"])

    def test_mono_display(self):
        compile_run(self.out, "mono", PORT_INC,
                    ["port/openkit/mono_panel.c", PORT_TEST + "/mono_test.c"])

    def test_keys(self):
        compile_run(self.out, "keys", ["hal/internal", "app/terminal/internal"],
                    ["app/terminal/src/input.c",
                     "app/terminal/src/keys_view.c", TEST + "/input_test.c"])

    def test_recorder(self):
        compile_run(self.out, "record", [MEDIA, "app/terminal/internal", "core/terminal/internal",
                                        "common/framework/include"],
                    [MEDIA + "/record_ogg.c", "core/terminal/src/record_actions.c",
                     "app/terminal/src/record_wave.c", TEST + "/record_test.c"])

    def test_media(self):
        for fast in (0, 1):
            with self.subTest(fast=fast):
                compile_run(self.out, "media", [MEDIA],
                            units(MEDIA, "g711_codec", "dev_playout") + [TEST + "/media_test.c"],
                            [f"-DXT_ALAW_LOOKUP={fast}"])

    def test_call_intent(self):
        boards = board_registry.load_boards(ROOT)
        for name, port in PORTS.items():
            if not port.touch:
                continue
            with self.subTest(board=name):
                board = board_registry.find_board(boards, name)
                _, product = select(ROOT, board, None)
                for filename, data in headers(ROOT, board, product).items():
                    (self.out / filename).write_bytes(data)
                compile_run(self.out, "request", [self.out, "net/terminal/internal", "net/terminal/src",
                                                   "common/framework/include", "/usr/include/cjson"],
                            ["net/terminal/src/call_intent.c", TEST + "/call_test.c"],
                            [f"-DXT_TEST_VIDEO={int(port.video)}"], libraries=["-lcjson"])

    def test_handoff_and_streams(self):
        boards = board_registry.load_boards(ROOT)
        framework = (units("port/host", "sys", "mem", "diag")
                     + units("port/common", "kv_worker", "log_store", "log_gate")
                     + units("common/framework/src", "framework", "commands", "settings", "task_scope")
                     + ["core/terminal/src/terminal.c",
                        "core/terminal/tests/terminal_test.c"])
        includes = [self.out, "common/framework/include", "common/framework/internal",
                    "core/terminal/internal", "port/include", "port/host/include", "port/common", "port/host"]
        tests = TRANSPORT + "/tests/terminal"
        for name, port in PORTS.items():
            with self.subTest(board=name):
                board = board_registry.find_board(boards, name)
                _, product = select(ROOT, board, None)
                for filename, data in headers(ROOT, board, product).items():
                    (self.out / filename).write_bytes(data)
                flags = [f"-DXT_TEST_VIDEO={int(port.video)}"]
                compile_run(self.out, "media_session", [TEST + "/mock"] + includes,
                            ["core/terminal/src/media_session.c", TEST + "/media_session_test.c"],
                            ["-DHWDEMO_GROUP_ROOM_EN", f"-DTIRTC_RECORDER={int(port.video)}"])
                compile_run(self.out, "progress", includes,
                            ["core/terminal/src/call_state.c", TEST + "/call_state_test.c"], flags)
                compile_run(self.out, "terminal", includes, units("port/host", "os", "kv_memory") + framework, flags)
                # Repeat against the actual OpenKit adapter, including the smaller
                # owner queue, the native KV worker and binary (not counted) wakes.
                services = (units("port/openkit", "os", "kv") + units(PORT_TEST, "os_host", "fs")
                            + framework)
                compile_run(self.out, "adapter", PORT_INC + includes, services, flags)
                compile_run(self.out, "session", includes + [TRANSPORT, tests + "/mock"],
                            [TRANSPORT + "/terminal_session.c", tests + "/session_test.c"], flags)
                compile_run(self.out, "stream", includes + [TRANSPORT, tests + "/mock"],
                            [TRANSPORT + "/terminal_streams.c", tests + "/streams_test.c"], flags)


if __name__ == "__main__":
    unittest.main()
