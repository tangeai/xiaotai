"""Output-only transform of pinned debug UART; leave UART bus APIs intact."""
import re
import sys
import os
from pathlib import Path


def transform(text):
    pattern = r"^define [^\n]*@putbyte\([^\n]*\{\n.*?^}\n"
    matches = list(re.finditer(pattern, text, re.S | re.M))
    if len(matches) != 1:
        raise ValueError("expected exactly one debug putbyte definition")
    match = matches[0]
    original = match.group()
    header = original.splitlines()[0]
    if not re.search(r"void @putbyte\(i8 signext %\w+\)", header):
        raise ValueError("unexpected debug UART ABI")
    raw = original.replace("@putbyte(", "@xiaotai_quiet_boot_putbyte(", 1)
    muted = header + "\nentry:\n  ret void\n}\n"
    return text[:match.start()] + raw + "\n" + muted + text[match.end():]


def recording_uart(ir):
    """Change only the debug init and expose its chosen port in cpu_quiet.a."""
    match = re.search(r'^define i32 @uart_init\(.*?^}', ir, re.M | re.S)
    if not match or '@debug = internal unnamed_addr global %struct.JL_UART_TypeDef*' not in ir:
        raise ValueError('unsupported debug UART')
    # The pinned BR28 debug clock uses /4 divisors. Preserve the SDK's
    # clock-change/deep-sleep behavior by setting the saved rate as well.
    body, n = re.subn(r'load i32, i32\* %baudrate, align 4,.*', 'add i32 0, 1000000', match.group())
    if n != 2 or 'store i32 %0, i32* @debug_baud' not in body:
        raise ValueError('unexpected UART rate loads')
    return ir[:match.start()] + body + ir[match.end():] + """
define i32* @x205_debug_uart() {
entry:
  %p = load %struct.JL_UART_TypeDef*, %struct.JL_UART_TypeDef** @debug, align 4
  %r = bitcast %struct.JL_UART_TypeDef* %p to i32*
  ret i32* %r
}
"""


if __name__ == "__main__":
    result = transform(Path(sys.argv[1]).read_text())
    if os.environ.get("BYLE_PROFILE") == "205REC":
        result = recording_uart(result)
    Path(sys.argv[2]).write_text(result)
