#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Record the exact application, supervisor and peripheral module built together."""
import hashlib
import json
from pathlib import Path
import re
import sys


def receipt(out, generated, label, wakeword, vision, rga, runtime_file=None):
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", label):
        raise ValueError("invalid local deployment label")
    options = (wakeword, vision, rga)
    if any(v not in ("0", "1") for v in options):
        raise ValueError("invalid build options")
    header = (generated / "xiaotai_product_config.h").read_text(encoding="utf-8")
    fields = dict(re.findall(r'^#define\s+XIAOTAI_(\w+)\s+"([^"\n]*)"', header, re.M))
    build = re.search(r'^#define\s+XIAOTAI_FIRMWARE_BUILD\s+(\d+)u?$', header, re.M)
    if not build:
        raise ValueError("no generated firmware build number")
    names = ("luckfox-tirtc", "tirtc-supervisor", "libxt-peripherals.so")
    inputs = {name: hashlib.sha256((out / name).read_bytes()).hexdigest() for name in names}
    profile, runtime_hash = None, None
    if wakeword == "1":
        if not runtime_file:
            raise ValueError("missing wake runtime build manifest")
        profile = json.loads((generated / "wake/profile.json").read_text(encoding="utf-8"))
        manifest = Path(runtime_file).read_bytes()
        props = dict(line.split("=", 1) for line in manifest.decode("utf-8").splitlines())
        if (props.get("target") != "arm" or props.get("float_abi") != "hard"
                or props.get("model_sha256", profile["model_sha256"]) != profile["model_sha256"]):
            raise ValueError("wrong wake runtime target or model")
        runtime_hash = hashlib.sha256(manifest).hexdigest()
    data = {
        "firmware_family": "xiaotai", "firmware_version": fields["FIRMWARE_VERSION"],
        "board": fields["BOARD_ID"], "product": fields["PRODUCT_ID"],
        "build_number": int(build[1]), "app_version": label,
        "app_sha256": inputs["luckfox-tirtc"], "inputs": inputs,
        "wake_profile": profile, "wake_runtime_sha256": runtime_hash,
        "wakeword": wakeword == "1", "vision_rknn": vision == "1", "rga": rga == "1",
        "features": fields["PRODUCT_FEATURES"].split(","), "status": "bring-up"
    }
    scratch = out / "features.json.tmp"
    scratch.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    scratch.replace(out / "features.json")


if __name__ == "__main__":
    receipt(Path(sys.argv[1]), Path(sys.argv[2]), *sys.argv[3:])
