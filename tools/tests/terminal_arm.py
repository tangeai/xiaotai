#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Replay integrated target tests on a Linux host with QEMU user mode.

The CMake targets share the release's compiled archives. No test objects
or fixture credentials are linked into the shipped program. The broker
and HTTPS endpoints bind to loopback only and use a fresh test CA.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

import terminal_cloud
import terminal_smoke


CASES = ("device", "tasks", "station_values", "cover", "queue", "http_stream", "transport", "mqtt_cycles",
         "packet", "cloud", "ai_turn", "call_inputs", "observation", "sound_worker", "local_handoff", "local_profile", "ringing",
         "integrated_av", "stream", "sound", "vision", "canvas", "local", "media_lease", "kv")


def replay(args):
    output = args.build.resolve(strict=True)
    app = args.package.resolve(strict=True)
    sysroot = args.sysroot.resolve(strict=True)
    if not (app / "bin/luckfox-tirtc").is_file() or not (app / "lib").is_dir():
        raise ValueError("expected an extracted application, including bin/ and lib/")
    if not (sysroot / "lib").is_dir() or not (sysroot / "usr/lib").is_dir():
        raise ValueError("expected the SDK sysroot")
    runner = [args.qemu, "-cpu", "cortex-a7", "-L", str(sysroot), "-E",
              f"LD_LIBRARY_PATH={app}/lib:{sysroot}/lib:{sysroot}/usr/lib"]
    receipt = (output / "features.json").read_bytes()
    if receipt != (app / "provenance/features.json").read_bytes():
        raise ValueError("build and package have different feature receipts")
    wake = json.loads(receipt)["wakeword"]
    if args.case and "wake" in args.case and not wake:
        raise ValueError("wake requires a build with a verified model pair")
    selected = args.case or [*CASES, *(["wake"] if wake else []), "startup"]
    # Fixtures create their transient files away from the source and package.
    with tempfile.TemporaryDirectory(prefix="xt-arm-") as scratch:
        previous = Path.cwd()
        try:
            os.chdir(scratch)
            for case in selected:
                print(f"ARM  {case}", flush=True)
                if case == "startup":
                    terminal_smoke.exercise(app / "bin/luckfox-tirtc", runner)
                    continue
                binary = output / ("xt_test_" + case)
                if case == "cloud":
                    terminal_cloud.exercise(binary, runner)
                else:
                    subprocess.run([*runner, str(binary)], check=True, timeout=120)
                    if case == "packet":
                        subprocess.run([*runner, str(binary), "inline"], check=True, timeout=120)
        finally:
            os.chdir(previous)
    print(f"ARM replay passed {len(selected)}/{len(selected)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True, help="CMake directory with target xt_arm_tests")
    parser.add_argument("--package", type=Path, required=True, help="verified extracted release directory")
    parser.add_argument("--sysroot", type=Path, required=True, help="matching target SDK sysroot")
    parser.add_argument("--qemu", default="qemu-arm")
    parser.add_argument("--case", choices=(*CASES, "wake", "startup"), action="append")
    replay(parser.parse_args())
