#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Embed a pinned int8 model, its matching classifier and quantization together."""
import argparse
import hashlib
import json
import struct
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ORIGINS = ROOT / "core/media/sense/third_party/voicute-kws"
REGISTRY = ORIGINS / "wake_profiles.json"


def tensor_parameters(data):
    """Read the two affine int8 tensors of the pinned single-subgraph TFLite model."""
    def scalar(offset, kind="I"):
        return struct.unpack_from("<" + kind, data, offset)[0]

    def indirect(offset):
        return offset + scalar(offset)

    def field(table, member):
        vtable = table - scalar(table, "i")
        slot = (2 + member) * 2
        offset = scalar(vtable + slot, "H") if slot < scalar(vtable, "H") else 0
        if not offset:
            raise ValueError("missing required model field")
        return table + offset

    def vector(table, member):
        start = indirect(field(table, member))
        return start + 4, scalar(start)

    subgraphs, count = vector(indirect(0), 2)
    if count != 1:
        raise ValueError("expected one subgraph")
    graph = indirect(subgraphs)
    tensors, count = vector(graph, 0)

    def tensor(member):
        indexes, size = vector(graph, member)
        index = scalar(indexes)
        if size != 1 or index >= count:
            raise ValueError("expected one tensor per direction")
        item = indirect(tensors + 4 * index)
        dims, rank = vector(item, 0)
        if rank > 4 or scalar(field(item, 1), "B") != 9:
            raise ValueError("expected int8 input and output")
        shape = tuple(scalar(dims + 4 * i) for i in range(rank))
        quantization = indirect(field(item, 4))
        scales, ns = vector(quantization, 2)
        zeros, nz = vector(quantization, 3)
        if ns != 1 or nz != 1:
            raise ValueError("expected per-tensor quantization")
        return shape, scalar(scales, "f"), scalar(zeros, "q")

    return tensor(1), tensor(2)


def coefficients():
    record = json.loads((ORIGINS / "provenance.json").read_text(encoding="utf-8"))
    entry = record["files"]["mel_filterbank.h"]
    src = ROOT / entry["repository_path"]
    data = src.read_bytes().replace(b"\r\n", b"\n")
    if hashlib.sha256(data).hexdigest() != entry["repository_sha256"]:
        raise ValueError("mel_filterbank.h does not match the verified coefficients")
    return data


def emit(path, data):
    if path.is_file() and path.read_bytes() == data:
        return
    # Build systems can run multiple producers for the same pinned pair.
    # Publish each complete file atomically on the destination filesystem.
    with tempfile.TemporaryDirectory(dir=path.parent) as tmp:
        scratch = Path(tmp) / path.name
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
    code += "alignas(16) static const unsigned char kTensorData[] = {\n"
    code += "".join("  " + ",".join(map(str, data[i:i+24])) + ",\n" for i in range(0, len(data), 24))
    code += "};\n"
    inputs, outputs = tensor_parameters(data)
    shape, scale, zero = inputs
    if (shape != (1, 98, 32) or not (0 < scale < float("inf")) or not -128 <= zero <= 127 or
            outputs != ((1, 256), profile["output_scale"], profile["output_zero"])):
        raise ValueError("wake tensor shape or output quantization disagrees with the selected pair")
    header = ("#pragma once\n"
              f'#define XT_WAKE_FRAMES {shape[1]}u\n'
              f'#define XT_WAKE_MELS {shape[2]}u\n'
              f'#define XT_WAKE_INPUT_SCALE {scale}f\n'
              f'#define XT_WAKE_INPUT_ZERO ({zero})\n'
              f'#define XT_WAKE_OUTPUT_SIZE {outputs[0][1]}u\n'
              f'#define XT_WAKE_OUTPUT_SCALE {outputs[1]}f\n'
              f'#define XT_WAKE_OUTPUT_ZERO ({outputs[2]})\n')
    record = json.dumps({"name": name, **profile}, indent=2, sort_keys=True) + "\n"
    filters = coefficients()
    dest.mkdir(parents=True, exist_ok=True)
    emit(dest / "mel_filterbank.h", filters)
    emit(dest / "tensor_data.inc", code.encode("ascii"))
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
    except (OSError, ValueError, struct.error) as exc:
        cli.error(str(exc))


if __name__ == "__main__":
    main()
