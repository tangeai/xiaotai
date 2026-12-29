# SPDX-License-Identifier: MIT
"""Run each generated product once in its own CI job, outside generic discovery."""
import json
import os
from pathlib import Path
import shutil
import tempfile
import unittest

from test_feature_pruning import BOARD, C3_BOARD, COMPANION, DOORBELL, ELDERLY_CARE, ROOT, generate, nm, run

PROJECT = ROOT / "tests/host/product_matrix"


class ProductMatrix(unittest.TestCase):
    def replay(self, manifest, board=BOARD):
        control = board == C3_BOARD
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory) / "build"
            generated = Path(directory) / "generated"
            generate(generated, manifest, board)
            args = ["cmake", "-S", PROJECT, "-B", build, "-DXIAOTAI_HOST_SANITIZE=ON",
                    f"-DXT_GENERATED={generated}", f"-DXT_EXPECT={manifest.parent.name}",
                    f"-DXT_CONTROL_ONLY={'ON' if control else 'OFF'}"]
            if shutil.which("ninja"):
                args += ["-G", "Ninja"]
            run(*args)
            run("cmake", "--build", build, "--parallel", str(min(8, os.cpu_count() or 2)),
                "--target", "matrix")
            binary = build / ("matrix_control" if control else "matrix_live")
            definitions, _ = nm(binary)
            self.assertIn(("", "live_sess_view_on_rtc_event_locked"), definitions)
            for name in ("live_sess_view_exec_io_op", "live_sess_view_talkback_stop_action_owner",
                         "live_sess_call_camera_toggle_action_owner"):
                self.assertEqual(("", name) in definitions, not control, name)
            print(run("ctest", "--test-dir", build, "-L", "^product_matrix$", "--no-tests=error",
                      "--output-on-failure"), flush=True)

    def test_companion(self):
        self.replay(COMPANION)

    def test_doorbell(self):
        self.replay(DOORBELL)

    def test_elderly_care(self):
        self.replay(ELDERLY_CARE)

    def test_remote_control(self):
        board = json.loads(C3_BOARD.read_text(encoding="utf-8"))
        self.assertEqual(board["peripherals"]["camera"]["presence"], "absent")
        self.replay(DOORBELL, C3_BOARD)


if __name__ == "__main__":
    unittest.main()
