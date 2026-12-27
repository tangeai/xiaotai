# SPDX-License-Identifier: MIT
"""Implement GNU --wrap for native Darwin test links, leaving shared inputs intact.

Apple ld has no per-reference wrapping. Clang emits thin 64-bit objects with
a trailing string table. Extend that table in private copies so relocations,
symbol indices and references local to the defining object stay unchanged.
"""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def redirect(obj, names):
    """Change only external undefined nlist_64 entries, never definitions."""
    if not obj.startswith(b'\xcf\xfa\xed\xfe'):
        raise ValueError("expected a native 64-bit Mach-O object")
    offset = 32  # mach_header_64
    for _ in range(struct.unpack_from("<I", obj, 16)[0]):
        cmd, size = struct.unpack_from("<II", obj, offset)
        if cmd == 2:  # LC_SYMTAB
            sym, count, strings, length = struct.unpack_from("<4I", obj, offset + 8)
            if strings + length > len(obj) or sym + 16 * count > strings:
                raise ValueError("invalid Mach-O symbol table")
            for pos in range(sym, sym + 16 * count, 16):
                index, kind, value = struct.unpack_from("<IB3xQ", obj, pos)
                if kind != 1 or value != 0:  # Exclude common symbols (n_value is their size).
                    continue
                start = strings + index
                replacement = names.get(bytes(obj[start:obj.index(0, start, strings + length)]))
                if replacement:
                    struct.pack_into("<I", obj, pos, len(obj) - strings)
                    obj.extend(replacement + b'\0')
            obj.extend(b'\0' * (-len(obj) % 8))
            struct.pack_into("<I", obj, offset + 20, len(obj) - strings)
            break
        offset += size
    return obj


def archive(data, names):
    """Keep BSD ar member names/order, rebuilding the index after sizes change."""
    result = bytearray(b'!<arch>\n')
    pos = 8
    while pos < len(data):
        header = data[pos:pos + 60]
        pos += 60
        size = int(header[48:58])
        prefix = int(header[3:16]) if header.startswith(b'#1/') else 0
        name = data[pos:pos + prefix]
        if header[58:] != b'`\n' or size < prefix or pos + size > len(data):
            raise ValueError("invalid BSD archive member")
        if not (name or header).startswith(b'__.SYMDEF'):
            obj = redirect(data[pos + prefix:pos + size], names)
            header[48:58] = f'{prefix + len(obj):<10}'.encode()
            result.extend(header + name + obj)
            if (prefix + len(obj)) % 2:
                result.extend(b'\n')
        pos += size + size % 2
    return result


def link(args, directory):
    names = {}
    command = []
    for arg in args:
        if arg.startswith(('--wrap=', '-Wl,--wrap=')):
            if command and command[-1] == '-Xlinker':
                command.pop()
            symbol = arg.split('=', 1)[1].encode()
            names[b'_' + symbol] = b'___wrap_' + symbol
            names[b'___real_' + symbol] = b'_' + symbol
        else:
            command.append({'--gc-sections': '-dead_strip',
                            '-Wl,--gc-sections': '-Wl,-dead_strip'}.get(arg, arg))

    copies = {}
    libraries = []
    for i, arg in enumerate(command):
        if not names or not arg.endswith(('.o', '.a')):
            continue
        if arg not in copies:
            data = bytearray(Path(arg).read_bytes())
            if not any(name + b'\0' in data for name in names):
                continue
            target = directory / f'{i}-{Path(arg).name}'
            if data.startswith(b'!<arch>\n'):
                target.write_bytes(archive(data, names))
                libraries.append(target)
            else:
                target.write_bytes(redirect(data, names))
            copies[arg] = str(target)
        command[i] = copies[arg]
    if libraries:
        subprocess.run(['ranlib', *libraries], check=True)
    return subprocess.call(command)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as temp:
        sys.exit(link(sys.argv[1:], Path(temp)))
