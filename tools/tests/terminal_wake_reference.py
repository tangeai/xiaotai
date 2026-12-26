#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Optional numerical cross-check for the six synthetic xt_test_wake vectors.

Run on a Linux host with NumPy and ai-edge-litert installed. The ARM test
writes only synthetic values. No recordings or network access are needed.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]
REGISTRY = ROOT / "core/media/sense/third_party/voicute-kws/wake_profiles.json"
VOICE = ROOT / "product/assets/models/nihaoxiaotai/nihaoxiaotai_v9.3_voice_r2_tflite"


def floats(text, name, shape, np):
    body = re.split(r"static const float " + name + r"\b", text, maxsplit=1)[1].split("=", 1)[1].split(";", 1)[0]
    return np.array(re.findall(r"[-+]?(?:[0-9]*\.)?[0-9]+(?:[eE][-+]?\d+)?", body),
                    dtype=np.float32).astype(np.float64).reshape(shape)


def front(np, idx, window, bank, scale, zero):
    if idx == 0:
        return np.full(3136, -128, dtype=np.int8)
    if idx == 1:
        return (np.arange(3136) % 256 - 128).astype(np.int8)
    samples = []
    state = idx
    for _ in range(16192):
        state = (1664525 * state + 1013904223) & 0xffffffff
        samples.append((state >> 17) - 16384)
    frames = np.lib.stride_tricks.sliding_window_view(np.asarray(samples), 512)[::160][:98]
    power = abs(np.fft.rfft(frames * window, axis=-1)) ** 2
    db = 10 * np.log10(np.maximum(power @ bank, 1e-10))
    mel = np.maximum(db, db.max() - 80) / 10 + 2
    return np.clip(np.rint(mel / scale) + zero, -128, 127).astype(np.int8).ravel()


def compare(fixture, pair, key):
    import numpy as np
    from ai_edge_litert.interpreter import Interpreter, OpResolverType

    selection = json.loads(REGISTRY.read_text(encoding="utf-8"))[key]
    raw = (pair / selection["filename"]).read_bytes()
    header = (pair / "head.h").read_bytes()
    if key == "voice-r2":
        header = header.replace(b"\r\n", b"\n")
    if (hashlib.sha256(raw).hexdigest() != selection["model_sha256"]
            or hashlib.sha256(header).hexdigest() != selection["head_sha256"]):
        raise ValueError("model/classifier pair does not match the selected profile")
    head = header.decode("utf-8")
    filters = (ROOT / "platforms/esp-idf/components/starter_voice/vendor/mel_filterbank.h").read_text(encoding="utf-8")
    window = floats(filters, "MEL_WINDOW", (512,), np)
    bank = floats(filters, "MEL_W", (257, 32), np)
    proto = floats(head, "KWS_PROTO_NORM", (5, 256), np)
    weight = floats(head, "KWS_FC_W", (5,), np)
    temp = floats(head, "KWS_ABS_TEMP", (), np)
    bias = floats(head, "KWS_FC_B", (), np)
    engine = Interpreter(model_content=raw, num_threads=1,
                         experimental_op_resolver_type=OpResolverType.BUILTIN_REF)
    engine.allocate_tensors()
    inp, = engine.get_input_details()
    out, = engine.get_output_details()
    if (tuple(inp["shape"]) != (1, 98, 32) or tuple(out["shape"]) != (1, 256)
            or inp["dtype"] != np.int8 or out["dtype"] != np.int8
            or inp["quantization"] != (0.05042155832052231, -128)
            or out["quantization"] != (selection["output_scale"], selection["output_zero"])):
        raise ValueError("tensor shape, type or quantization does not match")
    dtype = np.dtype([("frame", "i1", 3136), ("embedding", "i1", 256), ("score", "<f4")])
    records = np.frombuffer(fixture.read_bytes(), dtype=dtype)
    if len(records) != 6:
        raise ValueError("expected the six records written by xt_test_wake")
    for idx, (frame, embedding, score) in enumerate(records):
        expected = front(np, idx, window, bank, *inp["quantization"])
        diff = np.abs(frame.astype(np.int16) - expected)
        engine.set_tensor(inp["index"], frame.reshape(inp["shape"]))
        engine.invoke()
        reference = engine.get_tensor(out["index"]).ravel()
        np.testing.assert_array_equal(embedding, reference)
        scale, zero = out["quantization"]
        v = (reference.astype(np.float64) - zero) * scale
        logit = bias + weight @ (proto @ (v / (np.linalg.norm(v) + 1e-12)) / temp)
        probability = 1 / (1 + np.exp(-logit))
        np.testing.assert_allclose(float(score), probability, rtol=1e-5, atol=1e-8)
        print(f"vector={idx} mel_differences={np.count_nonzero(diff)} max_delta={diff.max()} "
              f"int8_exact=256/256 score={score:.9g} abs_error={abs(score - probability):.3g}")
        # Float32 FFT versus float64 may round to the adjacent quantization level.
        if diff.max() > 1 or np.count_nonzero(diff) > 3:
            raise ValueError("unexpected front-end mismatch")
    print(f"{key}: 6/6 synthetic vectors matched the reference")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("fixture", type=Path)
    cli.add_argument("--pair", type=Path, default=VOICE)
    cli.add_argument("--profile", choices=["legacy", "voice-r2"], default="voice-r2")
    args = cli.parse_args()
    compare(args.fixture, args.pair, args.profile)
