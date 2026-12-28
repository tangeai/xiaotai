# SPDX-License-Identifier: MIT
"""Configure the driver tests with relocated boards and no original board IDs."""

import json
from pathlib import Path
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[3]


def main():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for name in ("products", "tools"):
            (root / name).symlink_to(ROOT / name, target_is_directory=True)
        fixtures = sorted((ROOT / "boards").glob("*/*/tests/hal_drivers.cmake"))
        for index, fixture in enumerate(fixtures):
            source = fixture.parents[1]
            data = json.loads((source / "board.json").read_text(encoding="utf-8"))
            board = root / "boards" / "fixture" / f"panel-{index}"
            board.mkdir(parents=True)
            data["id"] = f"fixture-panel-{index}"
            (board / "board.json").write_text(json.dumps(data), encoding="utf-8")
            if data.get("wiring", {}).get("hooks"):
                shutil.copy(source / "board_hooks.c", board)
            # Same peripherals, but no board-specific tests on the new board.
            other = shutil.copytree(board, board.with_name(f"another-{index}"))
            data["id"] = f"fixture-another-{index}"
            (other / "board.json").write_text(json.dumps(data), encoding="utf-8")
            (board / "tests").mkdir()
            shutil.copy(fixture, board / "tests")

        (root / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.16)
project(driver_discovery C)
include("${REPO}/tests/host/xiaotai_host.cmake")
set(XIAOTAI_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(XIAOTAI_HOST_TESTS ON)
add_library(xiaotai_port INTERFACE)
add_library(xiaotai_hal INTERFACE)
add_subdirectory("${REPO}/hal/drivers" drivers)
foreach(target hal_power_gpio_idf hal_tca9554_amoled_hooks
               hal_st7789_pca9557_display hal_i2c_bus_concurrency_idf)
    get_target_property(sources ${target} SOURCES)
    file(WRITE "${CMAKE_BINARY_DIR}/${target}.txt" "${sources}")
endforeach()
""", encoding="utf-8")
        subprocess.run(["cmake", "-S", str(root), "-B", str(root / "build"),
                        f"-DREPO={ROOT}"], check=True)

        def selected(target, filename):
            sources = (root / "build" / f"{target}.txt").read_text(encoding="utf-8")
            [match] = [Path(p).resolve() for p in sources.split(";") if Path(p).name == filename]
            return match

        hooks = {selected("hal_power_gpio_idf", "board_hooks.c"),
                 selected("hal_tca9554_amoled_hooks", "board_hooks.c")}
        assert len(hooks) == 2 and hooks <= set(root.resolve().glob("boards/fixture/panel-*/board_hooks.c"))
        table = selected("hal_st7789_pca9557_display", "xiaotai_board_gen.c")
        assert table == selected("hal_i2c_bus_concurrency_idf", "xiaotai_board_gen.c")
        assert '"fixture-panel-' in table.read_text(encoding="utf-8")


if __name__ == "__main__":
    main()
