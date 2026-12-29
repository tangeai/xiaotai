# SPDX-License-Identifier: MIT
"""Check the OpenKit source snapshot, optionally exporting its original layout."""
import argparse
import hashlib
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parent
SOURCE = ROOT / "xiaotai-openluat-0.1.0"
PART = re.compile(rb'^#include "(resources/[\w.-]+\.inc)"\r?\n', re.MULTILINE)


def checked_path(folder, name):
    path = (folder / name).resolve()
    if not path.is_relative_to(folder) or path == folder:
        raise ValueError(f"Invalid path in source inventory: {name}")
    return path


def original_bytes(path, item):
    data = path.read_bytes()
    if item.get("resources"):
        # Only expand the plain C data arrays emitted in this checkout.
        def expand(match):
            return checked_path(path.parent, match[1].decode("ascii")).read_bytes()
        data = PART.sub(expand, data)
    for public, upstream in item.get("links", {}).items():
        data = data.replace(public.encode("utf-8"), upstream.encode("utf-8"))
    if "spaces" in item:
        lines = data.splitlines(keepends=True)
        for row, count in item["spaces"]:
            value = lines[row - 1]
            text = value.rstrip(b"\r\n")
            lines[row - 1] = text + b" " * count + value[len(text):]
        data = b"".join(lines)
    if "final_blank" in item:
        data += item["final_blank"].encode("ascii")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, help="New source directory outside the checkout")
    args = parser.parse_args()
    out = args.out.resolve() if args.out else None
    if out and (out.exists() or out.is_relative_to(ROOT)):
        parser.error("--out must name a new directory outside hezhouAir718")

    layout = json.loads((ROOT / "source-layout.json").read_bytes())
    manifest = (SOURCE / "SHA256SUMS").read_bytes()
    if hashlib.sha256(manifest).hexdigest() != layout["source_manifest"]:
        raise ValueError("The source manifest has changed")
    entries = {}
    for row in manifest.decode("utf-8").splitlines():
        digest, name = row.split("  ", 1)
        entries[name] = digest
    files = {}
    for name, digest in entries.items():
        path = checked_path(SOURCE, name)
        data = original_bytes(path, layout["checkout"].get(name, {}))
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Source verification failed: {name}")
        files[name] = data

    print(f"Verified {len(files)} source and interface files.")
    if out:
        out.mkdir(parents=True, exist_ok=False)
        files["SHA256SUMS"] = manifest
        for name, data in files.items():
            target = checked_path(out, name)
            target.parent.mkdir(parents=True, exist_ok=True)
            with target.open("xb") as stream:
                stream.write(data)
        print(f"Exported verified source to {out}")


if __name__ == "__main__":
    main()
