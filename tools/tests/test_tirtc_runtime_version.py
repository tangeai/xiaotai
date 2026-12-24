"""All active runtime adapters must report the version from the linked SDK."""
import re
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[2]
adapters = [
    (root / "platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c", "starter_tirtc_version"),
    (root / "platforms/beken/runtime/src/xiaotai_tirtc.c", "xiaotai_tirtc_version"),
]
# Compile the actual getters against a changing SDK response to catch stale literals.
for source, name in adapters:
    getter = re.search(r"const char \*" + name + r"\(void\)\s*\{[^}]*\}", source.read_text())
    assert getter, f"{source} lacks the runtime getter {name}"
    with tempfile.TemporaryDirectory() as directory:
        binary = Path(directory) / "version"
        program = """
#include <string.h>
static const char *sdk;
static const char *TiRtcGetVersion(void) { return sdk; }
""" + getter.group() + f"""
int main(void) {{
    sdk = "v1.2.3";
    if (strcmp({name}(), sdk)) return 1;
    sdk = "v7.8.9";
    return strcmp({name}(), sdk);
}}
"""
        subprocess.run(["cc", "-x", "c", "-", "-o", binary], input=program, text=True, check=True)
        subprocess.run([binary], check=True)

esp_startup = (root / "platforms/esp-idf/main/app_main.c").read_text()
bk_startup = (root / "platforms/beken/runtime/src/xiaotai_app.c").read_text()
assert re.search(r'ESP_LOGI\([^;]*starter_tirtc_version\(\)', esp_startup)
assert re.search(r'BK_LOGI\([^;]*xiaotai_tirtc_version\(\)', bk_startup)
