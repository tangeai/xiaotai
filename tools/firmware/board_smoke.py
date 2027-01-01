# SPDX-License-Identifier: MIT
"""No-code add-board gate: only one external JSON input, real HAL headers."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def new_board(root):
    board = json.loads((root / "boards/xmini/c3-v3/board.json").read_text(encoding="utf-8"))
    board.update(id="fixture-oled-mini", vendor="Fixture", model="OLED Mini", revision="A",
                 project_dir="firmware/esp-idf/app")
    board["migration"].pop("legacy_storage", None)  # A new board has no earlier firmware.
    board["wiring"]["buses"]["i2c"].update(sda_pin=3, scl_pin=2)
    board["wiring"]["devices"]["display"].update(mirror_y=False)
    board["peripherals"]["display"]["height"] = 32
    board["capabilities"].remove("buttons")
    board["keys"] = []
    del board["wiring"]["devices"]["buttons"]
    board["peripherals"]["buttons"] = {"presence": "absent"}
    return board


def smoke(root):
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        board = work / "board.json"
        board.write_text(json.dumps(new_board(root)), encoding="utf-8")
        out = work / "out"
        env = os.environ.copy()
        env.pop("XIAOTAI_TIRTC_DIR", None)
        # This fixture compiles only the generated board table. Keep SDK validation
        # and release errors active, but omit the dev link warning in this child.
        env["_XIAOTAI_TIRTC_WARNED"] = "1"
        subprocess.run([sys.executable, "-B", "tools/build_3_0.py", "--board", str(board),
                        "--product", "products/companion/product.json", "--out", str(out), "--generate-only"],
                       cwd=root, check=True, env=env, stdout=subprocess.PIPE)
        src = out / "project/generated/xiaotai_board_gen.c"
        code = src.read_text(encoding="ascii")
        for expected in ("xiaotai_board_selected", ".sda_pin = 3,", ".height = 32,",
                         "xiaotai_display_ssd1306_create", "xiaotai_audio_es8311_create", "xiaotai_network_wifi_create"):
            if expected not in code:
                raise ValueError("missing " + expected)
        if "button_gpio" in code or "xmini" in code or (out / "project/main/board_hooks.c").exists():
            raise ValueError("generated code contains an undeclared board dependency")
        compile_board(root, src, work)


def compile_board(root, src, work):
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    compiler = [cc] if cc else [sys.executable, "-m", "ziglang", "cc"]
    subprocess.run([*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-c", "-o", str(work / "board.o"),
                    "-Ihal/include", "-Ihal/drivers/include", "-Ihal/drivers/assembly", "-Ihal/drivers/camera/include",
                    "-Ihal/drivers/hosted/include", "-Iport/include", "-Iport/esp-idf/include", str(src)],
                   cwd=root, check=True)
