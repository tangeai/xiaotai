# SPDX-License-Identifier: MIT
"""Configure, reconfigure and build the real cloud composition target."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import generate_3_0_config as gen  # noqa: E402

BOARD = ROOT / "firmware/linux/xiaotai-linux-sample/manifest/linux-virtual-v3/board.json"
RECORDING = (ROOT / "product/assets/audio/prompts/wechat_auth_guide_8k.wav").read_bytes()
FLAG = "XIAOTAI_LOCAL_WECHAT_GUIDE"
AP_RECORDING = (ROOT / "product/assets/audio/prompts/ap_provisioning_guide_8k.wav").read_bytes()


def exercise(work, idf, cmake, generator):
    build = work / "build"
    generated = work / "generated"
    generated.mkdir()
    config = generated / "xiaotai_product_config.h"
    policy = generated / "xiaotai_product_policy_gen.h"
    asset = build / "cloud/xiaotai_live_start_prompts/wechat_guide_data.h"

    def select(product):
        files = gen.render(ROOT, BOARD, ROOT / "products" / product / "product.json")
        for path in (config, policy, generated / "xiaotai_3_0.cmake"):
            path.write_bytes(files[path.name])

    def configure(directory):
        subprocess.run([cmake, "-S", Path(__file__).with_name("guide_build"), "-B", build,
                        "-G", generator, f"-Didf={idf}", f"-DPROJECT_DIR={work}",
                        ("-UXIAOTAI_GENERATED_DIR" if directory is None else
                         f"-DXIAOTAI_GENERATED_DIR={directory}")], check=True)

    def check(name, enabled, ap=False, *, headless=True):
        subprocess.run([cmake, "--build", build, "--target", "xiaotai_live_start",
                        "--parallel", "3"], check=True)
        archive, definitions = (build / "target.txt").read_text().splitlines()
        flags = [d for d in definitions.split(";") if d.startswith(FLAG)]
        contents = Path(archive).read_bytes()
        exe, nm = (build / "headless.txt").read_text().splitlines()
        symbols = subprocess.check_output([nm, "-g", archive], text=True)
        keys = "headless_key_poll" in symbols
        console = "xiaotai_live_console_app" in symbols
        if keys != headless or console == headless:
            raise RuntimeError(f"{name}: unexpected UI assembly {keys=}, {console=}")
        if name == "enabled":
            subprocess.run([cmake, "--build", build, "--target", "headless_entry"], check=True)
            subprocess.run([exe], check=True, timeout=10)
            linked = subprocess.check_output([nm, exe], text=True)
            if "desk_console" in linked or "xiaotai_live_console_app" in linked:
                raise RuntimeError("unexpected console in headless link")
        copies = contents.count(RECORDING)
        if (("XIAOTAI_LOCAL_AP_GUIDE=1" in definitions.split(";")) != ap or
                contents.count(AP_RECORDING) != int(ap) or
                asset.with_name("ap_guide_data.h").exists() != ap):
            raise RuntimeError(f"{name}: unexpected AP guide selection")
        if (flags != ([FLAG + "=1"] if enabled else []) or
                copies != int(enabled) or asset.exists() != enabled):
            raise RuntimeError(f"{name}: {flags=}, {copies=}, header={asset.exists()}")

    select("voice-companion")
    # IDF must use PROJECT_DIR even with a conflicting generic setting.
    configure(work / "absent" if idf else generated)
    check("enabled", True)
    # Vary one selector at a time without manually rerunning configure.
    selected = config.read_bytes()
    config.write_bytes(re.sub(rb'(?m)^#define XIAOTAI_AP_GUIDE_PROMPT +.+$',
                              b'#define XIAOTAI_AP_GUIDE_PROMPT "ap_provisioning_guide_8k.wav"', selected))
    check("both guides", True, ap=True)
    config.write_bytes(selected)
    check("only WeChat restored", True)
    for key, value in ((b"XIAOTAI_PRODUCT_INTERACTION", b'"touch-full"'),
                       (b"XIAOTAI_FEATURE_WECHAT", b"0")):
        config.write_bytes(re.sub(rb"(?m)^#define " + key + rb" +.+$",
                                  b"#define " + key + b" " + value, selected))
        check(key.decode(), False, headless=key != b"XIAOTAI_PRODUCT_INTERACTION")
        config.write_bytes(selected)
        check("config restored", True)
    original = policy.read_bytes()
    policy.write_bytes(original.replace(b'"idle", "main", "double", "call_first_wechat"',
                                        b'"idle", "main", "double", "ai_start"'))
    check("different idle binding", False)
    policy.write_bytes(original)
    check("binding restored", True)
    if not idf:
        configure(None)
        check("no directory", False, headless=False)
        configure(generated)
        check("explicit directory", True)
    for product in ("companion", "doorbell", "elderly-care"):
        select(product)
        check(product, False, ap=product == "companion", headless=False)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        exercise(Path(temp), sys.argv[1] == "idf", *sys.argv[2:])
