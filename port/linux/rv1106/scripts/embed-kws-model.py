#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Embed a pinned int8 model, its matching classifier and quantization together."""
import argparse
import hashlib
import json
from pathlib import Path

REGISTRY = Path(__file__).resolve().parents[1] / "tools/wake_profiles.json"


def emit(path, data):
    if path.is_file() and path.read_bytes() == data:
        return
    scratch = path.with_suffix(path.suffix + ".tmp")
    scratch.write_bytes(data)
    scratch.replace(path)


def embed(name, source, dest, profile):
    model = source / profile["filename"]
    data = model.read_bytes()
    if (len(data) != 67336 or data[4:8] != b"TFL3"
            or hashlib.sha256(data).hexdigest() != profile["model_sha256"]):
        raise ValueError(f"{model.name} does not match {name}")
    head = (source / "head.h").read_bytes()
    if name == "voice-r2":
        # Git may normalize this tracked text file on checkout.
        head = head.replace(b"\r\n", b"\n")
    if hashlib.sha256(head).hexdigest() != profile["head_sha256"]:
        raise ValueError(f"head.h does not match {name}")
    code = "// Generated from a verified model pair.\n"
    code += "alignas(16) static const unsigned char kKwsModelData[] = {\n"
    code += "".join("  " + ",".join(map(str, data[i:i+24])) + ",\n" for i in range(0, len(data), 24))
    code += "};\n"
    header = ("#pragma once\n"
              f'#define XT_WAKE_OUTPUT_SCALE {profile["output_scale"]}f\n'
              f'#define XT_WAKE_OUTPUT_ZERO ({profile["output_zero"]})\n')
    record = json.dumps({"name": name, **profile}, indent=2, sort_keys=True) + "\n"
    dest.mkdir(parents=True, exist_ok=True)
    emit(dest / "kws_model_data.inc", code.encode("ascii"))
    emit(dest / "head.h", head)
    emit(dest / "xt_wake_profile.h", header.encode("ascii"))
    emit(dest / "profile.json", record.encode("ascii"))


def main():
    profiles = json.loads(REGISTRY.read_text(encoding="utf-8"))
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("profile", choices=sorted(profiles))
    cli.add_argument("source", type=Path)
    cli.add_argument("dest", type=Path)
    args = cli.parse_args()
    try:
        embed(args.profile, args.source, args.dest, profiles[args.profile])
    except (OSError, ValueError) as exc:
        cli.error(str(exc))


if __name__ == "__main__":
    main()
