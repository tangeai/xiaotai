"""Compile shared caption storage and inspect its ELF sections.

Host section attributes model ESP-IDF's external BSS contract, not PSRAM/cache
hardware. The native firmware ELF must also be inspected after an IDF build.
"""
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_s3_product_regressions import ROOT, function

SOURCE = ROOT / "platforms/esp-idf/components/starter_product/src/starter_product.c"


class CaptionMemory(unittest.TestCase):
    def compile_case(self, directory, external_bss=True):
        source = SOURCE.read_text()
        # Keep production preprocessor guards, declarations and their capacities.
        start = source.index("static char s_last_history_subtitle")
        end = source.index("static char s_call_result", start)
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#if CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY
#define EXT_RAM_BSS_ATTR __attribute__((section(".ext_ram.bss")))
#else
#define EXT_RAM_BSS_ATTR
#endif
''' + source[start:end] + function(source, "append_ai_history") + r'''
int main(void) {
    assert(sizeof(s_ai_history) == 2048 && sizeof(s_ai_display) == 2304);
    assert(s_ai_history[0] == 0 && s_ai_display[0] == 0);
    append_ai_history(NULL); append_ai_history("");
    append_ai_history("hello"); append_ai_history("hello");
    append_ai_history("world");
    assert(strcmp(s_ai_history, "hello\nworld") == 0);
    char long_caption[4096]; memset(long_caption, 'x', sizeof(long_caption)-1);
    long_caption[sizeof(long_caption)-1] = 0;
    append_ai_history(long_caption);
    assert(strlen(s_ai_history) == sizeof(s_ai_history)-1);
    snprintf(s_ai_display, sizeof(s_ai_display), "%s\n%s", s_ai_history, "next");
    assert(strlen(s_ai_display) == 2052);
    s_ai_history[0] = s_last_history_subtitle[0] = 0;
    append_ai_history("new session");
    assert(strcmp(s_ai_history, "new session") == 0);
    assert(s_ai_display[sizeof(s_ai_display)-1] == 0);
}
'''
        (directory / "caption.c").write_text(code)
        result = subprocess.run([
            "cc", "-std=c11", "-O0", "-Wall", "-Werror",
            f"-DCONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY={int(external_bss)}",
            str(directory / "caption.c"),
            "-o", str(directory / "caption")], capture_output=True, text=True)
        return result

    def test_caption_text_stays_in_internal_bss(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            result = self.compile_case(path)
            self.assertEqual(result.returncode, 0, result.stderr)
            subprocess.run([str(path / "caption")], check=True)
            symbols = subprocess.check_output(["objdump", "-t", str(path / "caption")], text=True)
            for name, size in (("s_ai_history", 2048), ("s_ai_display", 2304)):
                row = next(line.split() for line in symbols.splitlines() if line.endswith(" " + name))
                self.assertEqual(int(row[-2], 16), size)
                self.assertEqual(row[-3], ".bss")
            row = next(line.split() for line in symbols.splitlines()
                       if line.endswith(" s_last_history_subtitle"))
            self.assertEqual(row[-3], ".bss")

    def test_caption_text_without_external_bss(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = self.compile_case(Path(tmp), external_bss=False)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
