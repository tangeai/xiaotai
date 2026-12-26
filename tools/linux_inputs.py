# SPDX-License-Identifier: MIT
"""Prepare verified application sources outside the platform and source trees."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import tarfile
import tempfile
import urllib.request

import tirtc_sources as sdk

ROOT = Path(__file__).resolve().parents[1]
LVGL = json.loads((ROOT / "tools/firmware/lvgl_sources.json").read_text(encoding="utf-8"))
RTC_FILES = ("lib/libTiRTC.a", "include/tirtc/basedef.h", "include/tirtc/tgtrp.h",
             "include/tirtc/tiRTC.h", "include/tirtc/tiRTC_stat.h")


def prepare_tirtc(cache: Path, directory: Path | None = None) -> Path:
    """Compare installed files with their verified archive, including on cache hits."""
    data = sdk.load()
    entry = sdk.package(data, "rockchip-rv1103-linux")
    local = os.environ.get("TIRTC_ARCHIVE")
    archive = Path(local).expanduser() if local else sdk.fetch(data, entry, cache)
    sdk.verify(entry, archive)
    folder = entry["path"].rsplit("/", 1)[-1]
    target = directory if directory is not None else cache / folder
    if directory is not None and not target.is_dir():
        raise ValueError(f"TiRTC directory missing: {target}")
    inputs = {}
    with tarfile.open(archive, "r:gz") as bundle:
        for name in RTC_FILES:
            try:
                member = bundle.getmember(folder + "/" + name)
            except KeyError as exc:
                raise ValueError(f"TiRTC archive missing {name}") from exc
            if not member.isfile() or not 0 < member.size <= 32 * 1024 * 1024:
                raise ValueError(f"Invalid TiRTC archive member: {name}")
            inputs[name] = bundle.extractfile(member).read()
    if target.exists():
        for name, expected in inputs.items():
            path = target / name
            if (not path.is_file() or path.resolve() != target.resolve() / name
                    or path.stat().st_size != len(expected) or path.read_bytes() != expected):
                raise ValueError(f"TiRTC input differs from the official archive: {path}")
    else:
        cache.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=cache) as tmp:
            stage = Path(tmp) / "sdk"
            for name, content in inputs.items():
                path = stage / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(content)
            stage.rename(target)
    return target


def _lvgl_file(name: str) -> bool:
    if not name or "\\" in name or any(part in ("", ".", "..") for part in name.split("/")):
        return False
    return name in {"lvgl.h", "lvgl_private.h", "lv_version.h", "LICENCE.txt", "COPYRIGHTS.md"} or (
        name.startswith("src/") and name.endswith((".c", ".h")))


def check_lvgl(root: Path) -> None:
    records = {}
    for path in root.rglob("*"):
        if path.is_symlink():
            raise ValueError(f"LVGL source contains a symlink: {path}")
        if path.is_dir():
            continue
        name = path.relative_to(root).as_posix()
        if not path.is_file() or not _lvgl_file(name):
            raise ValueError(f"Unexpected LVGL source: {name}")
        digest = hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest()
        records[name] = f"{digest}  {name}\n"
    packed = "".join(records[name] for name in sorted(records)).encode("utf-8")
    if len(records) != LVGL["files"] or hashlib.sha256(packed).hexdigest() != LVGL["source_sha256"]:
        raise ValueError(f"LVGL {LVGL['version']} source set differs from its registered digest: {root}")


def prepare_lvgl(target: Path, local: Path | None = None) -> None:
    """Use the same release as the shared UI. Never overwrite an existing cache."""
    if target.exists():
        check_lvgl(target)
        return
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        stage = Path(tmp) / "sources"
        stage.mkdir()
        if local is not None and local.is_dir():
            for path in local.rglob("*"):
                name = path.relative_to(local).as_posix()
                if _lvgl_file(name):
                    if path.is_symlink() or not path.is_file():
                        raise ValueError(f"Invalid LVGL input: {path}")
                    (stage / name).parent.mkdir(exist_ok=True, parents=True)
                    shutil.copyfile(path, stage / name)
        else:
            archive = local or Path(tmp) / "sources.tgz"
            if local is None:
                with urllib.request.urlopen(LVGL["url"], timeout=120) as response, archive.open("wb") as out:
                    shutil.copyfileobj(response, out)
            if sdk.sha256(archive) != LVGL["archive_sha256"]:
                raise ValueError(f"LVGL archive SHA-256 mismatch: {archive}")
            prefix = "lvgl-" + LVGL["commit"] + "/"
            with tarfile.open(archive, "r|gz") as bundle:
                for member in bundle:
                    if not member.name.startswith(prefix):
                        continue
                    name = member.name[len(prefix):]
                    if not _lvgl_file(name):
                        continue
                    if not member.isfile():
                        raise ValueError(f"Invalid LVGL archive entry: {name}")
                    dest = stage / name
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    with dest.open("xb") as out:
                        shutil.copyfileobj(bundle.extractfile(member), out)
        check_lvgl(stage)
        stage.rename(target)
