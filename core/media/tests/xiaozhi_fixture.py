# SPDX-License-Identifier: MIT
"""Build a deterministic Uni448 v1 fixture through the production C emitter."""
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/firmware"))
from fetch_xiaozhi_wake_models import embed  # noqa: E402


def layer(inputs, outputs, weights=None, bias=0):
    def pad(data):
        return data + bytes(-len(data) % 16)

    w = bytearray(inputs * outputs)
    for index, value in (weights or {}).items():
        w[index] = value & 255
    return (pad(w) + pad(struct.pack("<i", bias) * outputs) +
            pad(struct.pack("<i", 0x7fffffff) * outputs) + pad(bytes(outputs)))


def model():
    # The v1 packed header includes all 16 residual shifts (288 bytes).
    header = bytearray(288)
    body = layer(9, 1) + layer(9, 1) + layer(10, 16)
    # A constant input and a dilated difference produce four consecutive
    # two-step pulses. Each selects one token, independent of microphone data.
    body += layer(16, 16, bias=64)
    taps = {}
    for i in range(4):
        taps[i * 5 + 4 - i] = 1
        taps[i * 5 + 3 - i] = -1
    body += layer(5, 16, taps) + layer(16, 16, {i * 17: 1 for i in range(4)})
    tokens = (216, 115, 345, 314)  # ni hao xiao tai
    body += layer(16, 448, {token * 16 + i: 64 for i, token in enumerate(tokens)})
    struct.pack_into("<4s12HI", header, 0, b"XZWK", 1, 0, 40, 1, 1, 16, 16, 1, 5,
                     448, 0, 40, len(header) + len(body))
    header[32] = 2  # dilations[0]
    header[80] = 1  # res_b[0]
    return header + body


if __name__ == "__main__":
    Path(sys.argv[1]).write_bytes(embed("synthetic.xzwk", model()))
