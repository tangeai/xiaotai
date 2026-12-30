# SPDX-License-Identifier: MIT
"""Native MinGW probes for the Windows sample, isolated from the caller's console."""
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run_win_sample as sample


@unittest.skipUnless(sys.platform == "win32" and shutil.which("gcc"), "needs native MinGW GCC")
class WindowsSample(unittest.TestCase):
    def build(self, probe, source, *flags):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        exe = Path(tmp.name) / "probe.exe"
        subprocess.run(["gcc", "-std=gnu11", "-Werror", *flags,
                        *(f"-I{path}" for path in sample.INCLUDES), str(source),
                        "-x", "c", "-", "-o", str(exe)], input=probe.encode(), check=True)
        return exe

    def test_random_across_processes(self):
        exe = self.build(r"""
#include <stdio.h>
#include "xiaotai/port/sys.h"
int main(void) {
    for (int i = 0; i < 8; ++i) printf("%u\n", (unsigned)xiaotai_random());
    return 0;
}
""", sample.PORT / "host/sys.c", "-include", "xiaotai_win32_compat.h")
        runs = [subprocess.check_output([exe], timeout=10).split() for _ in range(3)]
        self.assertTrue(all(any(int(n) >> 16 for n in run) for run in runs))
        self.assertEqual(len(set(map(tuple, runs))), len(runs))

    def test_console_pages(self):
        exe = self.build(r"""
#undef main
#include <windows.h>
#include "xiaotai/app_start.h"
int sample_main(void);
static UINT input, output;
int xiaotai_app_run_console(const xiaotai_app_info_t *info) {
    return GetConsoleCP() == input && GetConsoleOutputCP() == output ? 7 : 8;
}
int main(void) {
    if (!SetConsoleCP(936) || !SetConsoleOutputCP(437)) return 1;
    input = output = CP_UTF8;
    if (sample_main() != 7) return 2;
    if (GetConsoleCP() != 936 || GetConsoleOutputCP() != 437) return 3;
    HANDLE reader, writer;
    if (!CreatePipe(&reader, &writer, NULL, 0)) return 4;
    if (!SetStdHandle(STD_INPUT_HANDLE, reader) || !SetStdHandle(STD_OUTPUT_HANDLE, writer)) return 5;
    input = 936;
    output = 437;
    return sample_main() == 7 ? 0 : 6;
}
""", sample.SAMPLE / "main/main.c", "-Dmain=sample_main")
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
        subprocess.run([exe], startupinfo=startup, creationflags=subprocess.CREATE_NEW_CONSOLE,
                       timeout=10, check=True)


if __name__ == "__main__":
    unittest.main()
