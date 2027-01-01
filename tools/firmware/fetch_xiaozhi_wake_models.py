#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fetch pinned XZWK weights or embed one verified model in a C source file."""
import argparse
import hashlib
import json
import re
import struct
import tempfile
import urllib.request
from http.client import HTTPException
from pathlib import Path
from urllib.parse import urlparse

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = ROOT / "core/media/sense/third_party/xiaozhi-wake/models_manifest.json"
NAMES = ("xzwk-v1-tiny.xzwk", "xzwk-v1-small.xzwk")


def atomic_write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as stream:
        temporary = Path(stream.name)
        try:
            stream.write(data)
            stream.close()
            temporary.replace(path)
        finally:
            temporary.unlink(missing_ok=True)


def verify(data, record):
    if len(data) != record["size_bytes"]:
        raise ValueError("size mismatch")
    magic, version = struct.unpack_from("<4sH", data)
    if magic != b"XZWK" or record["magic"] != "XZWK":
        raise ValueError("magic mismatch")
    if version != 1 or type(record["version"]) is not int or record["version"] != 1:
        raise ValueError("version mismatch")
    if hashlib.sha256(data).hexdigest() != record["sha256"]:
        raise ValueError("SHA256 mismatch")


def require_https(url):
    if not isinstance(url, str) or any(c.isspace() or not c.isprintable() for c in url):
        raise ValueError("expected an HTTPS URL without whitespace")
    parsed = urlparse(url)
    if parsed.scheme != "https" or not parsed.netloc or not parsed.hostname:
        raise ValueError("expected an HTTPS URL with a host")


def obtain(path, record, offline):
    size = record["size_bytes"]
    if type(size) is not int or size < 6 or not re.fullmatch("[0-9a-f]{64}", record["sha256"]):
        raise ValueError("invalid size or SHA256 in manifest")
    if path.is_symlink():
        raise ValueError("refusing cache symlink")
    if path.exists():
        with path.open("rb") as stream:
            data = stream.read(size + 1)
        try:
            verify(data, record)
        except ValueError:
            path.unlink()
            raise
        return data
    if offline:
        raise ValueError("model missing from offline cache")
    url = record["url"]
    require_https(url)
    with urllib.request.urlopen(url, timeout=60) as response:
        require_https(response.url)
        data = response.read(size + 1)
    verify(data, record)
    atomic_write(path, data)
    return data


def embed(name, data):
    rows = ["    " + ", ".join(f"0x{x:02x}" for x in data[i:i + 16]) + ","
            for i in range(0, len(data), 16)]
    return (f"""/* {name} SHA-256: {hashlib.sha256(data).hexdigest()} */
#include <stddef.h>

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Alignas(16)
#elif defined(_MSC_VER)
__declspec(align(16))
#elif defined(__GNUC__) || defined(__clang__)
__attribute__((aligned(16)))
#else
#error "XZWK requires 16-byte alignment support"
#endif
const unsigned char xiaozhi_wake_model[] = {{
""" + "\n".join(rows) + """
};
const size_t xiaozhi_wake_model_size = sizeof xiaozhi_wake_model;
""").encode("ascii")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=MANIFEST)
    parser.add_argument("--cache-dir", type=Path, required=True)
    parser.add_argument("--model", choices=NAMES, help="default: fetch all models")
    parser.add_argument("--offline", action="store_true", help="require a verified cache hit")
    parser.add_argument("--embed-out", type=Path, help="generate a .c file for --model")
    args = parser.parse_args()
    if args.embed_out and (not args.model or args.embed_out.suffix != ".c"):
        parser.error("--embed-out requires --model and a .c destination")
    try:
        models = json.loads(args.manifest.read_text(encoding="utf-8"))["models"]
        if not isinstance(models, dict) or set(models) != set(NAMES):
            raise ValueError("missing or unknown model name in manifest")
        for name in ([args.model] if args.model else NAMES):
            path = args.cache_dir / name
            data = obtain(path, models[name], args.offline)
            if args.embed_out:
                atomic_write(args.embed_out, embed(name, data))
            print(f"{name}: {len(data)} bytes verified")
    except (OSError, HTTPException, KeyError, TypeError, ValueError, OverflowError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
