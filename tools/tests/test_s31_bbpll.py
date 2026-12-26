# SPDX-License-Identifier: MIT
"""Link the real port archive against register recorders; no device access."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("cmake"), "needs a Linux CMake host")
class S31ClockTest(unittest.TestCase):
    def test_only_generated_s31_before_idf_62_restores_clocks(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / "soc").mkdir()
            (work / "soc/hp_alive_sys_reg.h").write_text("", encoding="ascii")
            (work / "soc/pmu_reg.h").write_text("", encoding="ascii")
            (work / "soc/soc.h").write_text(REGISTERS, encoding="ascii")
            (work / "esp_idf_version.h").write_text(
                "#define ESP_IDF_VERSION_VAL(x,y,z) ((x)*10000+(y)*100+(z))\n", encoding="ascii")
            (work / "empty.c").write_text("void xiaotai_port_cache_arbiter_link(void) {}\n", encoding="ascii")
            (work / "main.c").write_text(MAIN, encoding="ascii")
            (work / "CMakeLists.txt").write_text(PROJECT, encoding="ascii")
            for chip, generated, version, expected in (("esp32s31", 1, 60101, 4), ("esp32s31", 0, 60101, 0),
                                                       ("esp32s31", 1, 60200, 0), ("esp32s3", 1, 60101, 0)):
                with self.subTest(chip=chip, generated=generated, version=version):
                    out = work / f"{chip}-{generated}-{version}"
                    subprocess.run(["cmake", "-S", work, "-B", out, f"-DREPO={ROOT}", f"-DIDF_TARGET={chip}",
                                    f"-DXIAOTAI_GENERATED_BOARD={generated}", f"-DVERSION_CODE={version}"],
                                   check=True, stdout=subprocess.DEVNULL)
                    subprocess.run(["cmake", "--build", out], check=True, stdout=subprocess.DEVNULL)
                    self.assertEqual(subprocess.check_output([out / "boot"], text=True).strip(), str(expected))


PROJECT = r'''
cmake_minimum_required(VERSION 3.22)
project(clock_test C)
set(ESP_PLATFORM ON)
if(IDF_TARGET STREQUAL "esp32s31")
    set(CONFIG_IDF_TARGET_ESP32S31 ON)
endif()
set(COMPONENT_LIB port_archive)
function(idf_build_get_property)
endfunction()
function(idf_component_get_property)
endfunction()
function(idf_component_register)
    add_library(port_archive STATIC "${CMAKE_SOURCE_DIR}/empty.c")
    target_include_directories(port_archive PRIVATE "${CMAKE_SOURCE_DIR}")
    target_compile_definitions(port_archive PRIVATE ESP_IDF_VERSION=${VERSION_CODE})
endfunction()
add_subdirectory("${REPO}/port" port)
add_executable(boot main.c)
target_link_libraries(boot PRIVATE port_archive)
target_link_options(boot PRIVATE "LINKER:--gc-sections")
'''

REGISTERS = r'''
void record(unsigned reg, unsigned mask);
#define SET_PERI_REG_MASK(reg, mask) record(reg, mask)
#define PMU_IMM_HP_CK_POWER_1_REG 1
#define HP_ALIVE_SYS_HP_CLK_CTRL_REG 2
#define PMU_HP_ACTIVE_HP_CK_POWER_REG 3
#define PMU_TIE_HIGH_XPD_BBPLL 1
#define PMU_TIE_HIGH_XPD_BBPLL_I2C 2
#define PMU_TIE_HIGH_GLOBAL_BBPLL_ICG 4
#define HP_ALIVE_SYS_HP_SPLL_480M_CLK_EN 8
#define PMU_HP_ACTIVE_XPD_BBPLL_I2C 16
#define PMU_HP_ACTIVE_XPD_BBPLL 32
'''

MAIN = r'''
#include <assert.h>
#include <stdio.h>
static unsigned writes;
void record(unsigned reg, unsigned mask)
{
    static const unsigned regs[] = {1, 1, 2, 3}, masks[] = {3, 4, 8, 48};
    assert(writes < 4 && reg == regs[writes] && mask == masks[writes]);
    ++writes;
}
int main(void)
{
    printf("%u\n", writes);
    return 0;
}
'''

if __name__ == "__main__":
    unittest.main()
