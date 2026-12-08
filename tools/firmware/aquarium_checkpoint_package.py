"""Package the firmware-owned aquarium dialect using the existing XSA format."""

import argparse
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from script_package import pack


def compact(source: str) -> bytes:
    # The aquarium source uses only identifiers, integer literals and
    # operators. Reject string literals and long brackets, whose layout
    # would be significant, rather than applying this to arbitrary Lua.
    if re.search(r"[\x00'\"\\]|\[=*\[", source):
        raise ValueError("aquarium source contains a literal outside the packaging subset")
    source = "\n".join(line.split("--", 1)[0] for line in source.splitlines()).strip()
    tokens = re.findall(r"\w+|//|<<|>>|==|~=|<=|>=|[^\s]", source, re.ASCII)
    output = []
    previous = ""
    for token in tokens:
        if previous and (
            (previous[-1].isalnum() or previous[-1] == "_")
            and (token[0].isalnum() or token[0] == "_")
            or previous[-1] + token[0] in {"--", "//", "<<", ">>", "==", "~=", "<=", ">=", ".."}
        ):
            output.append(" ")
        output.append(token)
        previous = token
    return "".join(output).encode("ascii")


def split_roles(source: str) -> tuple[str, str]:
    shared, render = source.split("if host.checkpoint_role == 2 then\n", 1)
    render, business = render.split("\nend\n\nif host.checkpoint_role~=1 then return nil end\n", 1)
    return shared + business, shared + render + "\n"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--business", type=Path)
    parser.add_argument("--render", type=Path)
    args = parser.parse_args()
    source = args.source.read_text()
    args.output.write_bytes(pack("lua", "aquarm", 6, compact(source), 1))
    business, render = split_roles(source)
    if args.business:
        args.business.write_text(business)
    if args.render:
        args.render.write_text(render)
