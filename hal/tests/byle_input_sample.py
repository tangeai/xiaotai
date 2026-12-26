# SPDX-License-Identifier: MIT
"""Project the unregistered sample into the private HAL test build."""
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from firmware import board_codegen
from generate_3_0_config import c_string


if __name__ == "__main__":
    sample, output = map(Path, sys.argv[1:])
    board = json.loads(sample.read_text(encoding="utf-8"))
    key, = board["keys"]
    if not key["software_readable"]:
        raise ValueError("ACE86S requires a readable key")
    role = c_string(key.get("as", key["name"]))
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(board_codegen.managed_header(board, c_string)
                       + f"#define TEST_KEY_ROLE {role}\n".encode("ascii"))
