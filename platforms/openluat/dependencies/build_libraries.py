# SPDX-License-Identifier: MIT
"""Build the offline application library cache from pinned public source archives."""
import argparse
import hashlib
import io
import json
from pathlib import Path
import subprocess
import tempfile
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED

HERE = Path(__file__).resolve().parent
KIT = HERE.parent / "xiaotai-openluat-0.1.0" / "openkit"
SOURCES = {
    "lvgl": ("lvgl.zip", ""),
    "opus": ("opus.zip", ""),
    "json": ("luatos.zip", "components/cjson/"),
}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def stage_sources(folder, temp, names):
    for component, (archive, prefix) in SOURCES.items():
        with ZipFile(folder / archive) as src:
            top = src.namelist()[0].split("/", 1)[0]
            for rel, expected in names.items():
                vendor, name = rel.split("/", 1)
                if vendor != component:
                    continue
                dest = (temp / rel).resolve()
                if not dest.is_relative_to(temp):
                    raise ValueError(f"Unexpected source path: {rel}")
                entry = src.getinfo(f"{top}/{prefix}{name}")
                if entry.file_size > 2 * 1024 * 1024:
                    raise ValueError(f"Unexpected input size: {rel}")
                data = src.read(entry)
                if digest(data) != expected:
                    raise ValueError(f"Incorrect upstream source: {rel}")
                dest.parent.mkdir(exist_ok=True, parents=True)
                dest.write_bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cache", type=Path, help="Folder with lvgl.zip, opus.zip and luatos.zip")
    args = parser.parse_args()
    cache = args.cache.resolve()
    meta = json.loads((KIT / "libraries.json").read_bytes())
    output = cache / "openkit" / "openkit-libraries.zip"
    if output.exists():
        if digest(output.read_bytes()) != meta["sha256"]:
            raise ValueError(f"Refusing to overwrite an unexpected library archive: {output}")
        print("Library archive verified", meta["sha256"])
        return
    names = {}
    for row in (HERE / "inputs.sha256").read_text(encoding="utf-8").splitlines():
        expected, rel = row.split("  ", 1)
        names[rel] = expected
    with tempfile.TemporaryDirectory(prefix="openkit-", dir=cache) as temp_name:
        temp = Path(temp_name).resolve()
        stage_sources(cache, temp, names)
        subprocess.run(
            ["git", "-c", "core.autocrlf=false", "apply", "--no-index", str(HERE / "openkit.patch")],
            check=True, cwd=temp,
        )
        buf = io.BytesIO()
        with ZipFile(buf, "w") as archive:
            for rel in names:
                entry = ZipInfo(rel, date_time=(2026, 12, 17, 0, 0, 0))
                entry.create_system = 0
                archive.writestr(entry, (temp / rel).read_bytes(), compress_type=ZIP_DEFLATED,
                                 compresslevel=6)
        result = buf.getvalue()
        if digest(result) != meta["sha256"]:
            raise ValueError("Library archive mismatch. Check Python, zlib and the pinned source archives.")
        output.parent.mkdir(exist_ok=True, parents=True)
        with output.open("xb") as stream:
            stream.write(result)
        print("Library archive built and verified", meta["sha256"])


if __name__ == "__main__":
    main()
