#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build an isolated OpenKit checkout with the selected 3.0 board and product."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from firmware.board_registry import find_board, load_boards, ManifestError
from firmware.openkit import PORTS, select
from firmware.openkit_project import assemble
from firmware.openkit_sources import KIT, build_env, extract, index


ROOT = Path(__file__).resolve().parents[1]


@contextmanager
def exclusive(sdk: Path):
    """The SDK patch, generated sources and build tree belong to one writer."""
    sdk.parent.mkdir(parents=True, exist_ok=True)
    lock = sdk.with_name(sdk.name + ".openkit-lock")
    with lock.open("x", encoding="ascii") as stream:
        try:
            stream.write(str(os.getpid()))
            stream.flush()
            yield
        finally:
            stream.close()
            lock.unlink()


def packages(folder: Path, variant: str) -> dict[Path, tuple[int, int]]:
    pattern = re.compile(r"\d{4}(?:_\d{2}){5}_" + variant.replace("-", "_") + r"\.binpkg")
    return {file: (file.stat().st_mtime_ns, file.stat().st_size)
            for file in folder.glob("*.binpkg") if pattern.fullmatch(file.name)}


def package_paths(sdk: Path, out: Path, variant: str, env: dict[str, str]) -> tuple[Path, Path]:
    """Use the same verified partition plan as the native packer."""
    folder = sdk / KIT / "firmware"
    profile = env.get("TIRTC_BASE_PROFILE") or "openkit"
    layout = env.get("TIRTC_PARTITION_LAYOUT")
    if profile == "openkit" and not layout:
        return folder / variant, out

    command = [sys.executable, "-B", str(sdk / KIT / "base_package.py"), str(sdk), profile, variant]
    if layout:
        command.extend(["--partition-layout", layout])
    plan = json.loads(subprocess.check_output(command, cwd=sdk, env=env))
    suffix = plan.get("suffix", "")
    if not re.fullmatch(r"_[a-z0-9_]+", suffix):
        raise ValueError("invalid OpenKit package directory suffix")
    name = variant + suffix
    return folder / name, out / name


def publish(source: Path, out: Path) -> None:
    sums = (source.parent / "SHA256SUMS.txt").read_text(encoding="utf-8-sig").splitlines()
    data = source.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    entry = f"{digest}  {source.name}"
    if not data or entry not in sums:
        raise ValueError("OpenKit did not verify the new full image")
    out.mkdir(parents=True, exist_ok=True)
    with exclusive(out / "packages"):
        manifest = out / "SHA256SUMS.txt"
        target = out / source.name
        if manifest.is_symlink() or target.is_symlink():
            raise ValueError("refusing to replace a linked output")
        entries = {}
        if manifest.exists():
            for line in manifest.read_text(encoding="utf-8-sig").splitlines():
                match = re.fullmatch(r"([a-f0-9]{64})  (\d{4}(?:_\d{2}){5}_(?:lite|pro|hm_pro)\.binpkg)", line)
                if not match or match[2] in entries:
                    raise ValueError("unrecognized or duplicate checksum entry, choose a fresh --out directory")
                entries[match[2]] = match[1]
        if entries.get(source.name, digest) != digest or (target.exists() and target.read_bytes() != data):
            raise ValueError("output filename already belongs to a different image")
        entries[source.name] = digest
        with tempfile.TemporaryDirectory(dir=out) as temp:
            staging = Path(temp)
            sums_data = "".join(f"{value}  {name}\n" for name, value in sorted(entries.items()))
            (staging / manifest.name).write_bytes(sums_data.encode("ascii"))
            if not target.exists():
                (staging / source.name).write_bytes(data)
                (staging / source.name).replace(target)
            (staging / manifest.name).replace(manifest)
    print(f"OpenKit: {out / source.name} ({len(data)} bytes, sha256 {digest})")


def build(args: argparse.Namespace) -> None:
    if os.environ.get("XIAOTAI_BUILD_PROFILE") == "release":
        raise ValueError("OpenKit boards are in bring-up, release builds are disabled")
    board = find_board(load_boards(ROOT), args.board)
    port, product = select(ROOT, board, args.product)
    if args.tirtc_dir is not None and not port.video:
        raise ValueError("--tirtc-dir is specific to the video port")
    if os.name != "nt":
        raise ValueError("OpenKit full-image packaging requires Windows and the vendor toolchain")
    out = (args.out or ROOT / "build" / "openkit" / board.id).resolve()
    sdk = Path(os.environ.get("XIAOTAI_OPENKIT_SDK", out / "sdk")).expanduser().resolve()
    if out == ROOT or ROOT.is_relative_to(out):
        raise ValueError("choose a dedicated output directory")
    if ROOT.is_relative_to(sdk) or out.is_relative_to(sdk):
        raise ValueError("use a dedicated OpenKit SDK checkout separate from the output directory")
    env = {**build_env(), "TIRTC_PYTHON": sys.executable, "PYTHONUTF8": "1"}
    archive = env.get("XIAOTAI_F6D_D_ARCHIVE")
    install = []
    if archive:
        if port.video or (env.get("TIRTC_BASE_PROFILE") or "openkit") == "openkit":
            raise ValueError("select a PM test base with TIRTC_BASE_PROFILE before supplying an archive")
        install = ["--f6d-d-archive", str(Path(archive).expanduser().resolve(strict=True))]
    with exclusive(sdk), tempfile.TemporaryDirectory(prefix="xt3-") as folder:
        overlay = extract(ROOT, Path(folder), port)
        assemble(ROOT, overlay, board, port, product)
        index(overlay)
        setup = [sys.executable, "-B", str(overlay / "tools/setup_sdk.py"), "--product",
                 "hm-pro" if port.video else "pm", "--sdk-dir", str(sdk)]
        if args.tirtc_dir is not None:
            setup.extend(["--tirtc-sdk-dir", str(args.tirtc_dir.resolve(strict=True))])
        for check in (install, ["--check"]):
            subprocess.run(setup + check, cwd=overlay, env=env, check=True)
        directory, destination = package_paths(sdk, out, port.variant, env)
        before = packages(directory, port.variant)
        subprocess.run(["cmd.exe", "/d", "/c", "build.bat"], cwd=sdk / KIT / port.bsp,
                       env=env, check=True)
        current = packages(directory, port.variant)
        changed = [p for p, stamp in current.items() if before.get(p) != stamp]
        if len(changed) != 1:
            raise ValueError("expected one new full OpenKit package")
        publish(changed[0], destination)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", required=True, choices=sorted(PORTS))
    parser.add_argument("--product", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--tirtc-dir", type=Path)
    try:
        build(parser.parse_args())
    except (ManifestError, OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"OpenKit build failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
