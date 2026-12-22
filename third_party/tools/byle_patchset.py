"""Check the pinned SDK and replay the whole patch set before touching its files."""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import sys
import tempfile

THIRD = Path(__file__).resolve().parents[1]
PATCHES = THIRD / "patches"


def git(root, *args, data=None):
    return subprocess.run(["git", "-C", str(root), *args], input=data,
                          stdout=subprocess.PIPE, check=True).stdout


def blob(data):
    # index lines describe LF-normalized Git blobs. The vendor mixes LF and CRLF.
    return hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest()


def read_series():
    names = [line.strip() for line in (PATCHES / "series").read_text().splitlines()
             if line.strip() and not line.lstrip().startswith("#")]
    if not names or len(set(names)) != len(names) or set(names) != {
            p.name for p in PATCHES.glob("*.patch.in")}:
        raise ValueError("series must list each patch template exactly once")
    entries = {}
    for name in names:
        content = (PATCHES / name).read_bytes().replace(b"\r\n", b"\n")
        for section in re.split(rb"(?m)(?=^diff --git )", content):
            if not section:
                continue
            header = re.match(
                rb"diff --git a/([\w./-]+) b/\1\nindex ([a-f0-9]{40})\.\.([a-f0-9]{40}) 100644\n"
                rb"--- a/\1\n\+\+\+ b/\1\n", section)
            if not header:
                raise ValueError(f"{name}: expected a full-index template")
            path, old, new = (v.decode() for v in header.groups())
            if path in entries or path.startswith("/") or ".." in path.split("/"):
                raise ValueError(f"{name}: duplicate or unsafe path {path}")
            entries[path] = (old, new, section[header.end():])
    return entries


def render(path, original, template):
    """Zero-context hunks use the pinned SDK for deletions and local copies.

    Ranges follow unified diff numbering. @copy A:B [indent] reuses lines
    A through B of this same original file, never a path or a shell command.
    """
    source = original.splitlines(keepends=True)
    result = []
    cursor = 0
    for block in re.split(rb"(?m)(?=^@@ )", template):
        if not block:
            continue
        title, _, body = block.partition(b"\n")
        match = re.fullmatch(rb"@@ -(\d+),(\d+) \+(\d+),(\d+) @@", title)
        if not match:
            raise ValueError(f"{path}: invalid hunk header")
        start, removed, dest, added = map(int, match.groups())
        pos = start - 1 if removed else start
        if pos < cursor or pos + removed > len(source):
            raise ValueError(f"{path}: out-of-order or invalid source range")
        result.extend(source[cursor:pos])
        cursor = pos + removed
        before = len(result)
        if dest != before + (1 if added else 0):
            raise ValueError(f"{path}: inconsistent destination")
        for line in body.splitlines(keepends=True):
            if line.startswith(b"+"):
                result.append(line[1:])
                continue
            copy = re.fullmatch(rb"@copy (\d+):(\d+)(?: (\d{1,2})( keep-trailing)?)?\n", line)
            if not copy:
                raise ValueError(f"{path}: expected an addition or source reference")
            first, last = int(copy[1]), int(copy[2])
            if not 1 <= first <= last <= len(source):
                raise ValueError(f"{path}: invalid copy range")
            chunk = source[first - 1:last]
            if copy[3] is not None:
                indent = b" " * int(copy[3])
                if copy[4]:
                    chunk = [indent + row.lstrip(b" \t") for row in chunk]
                else:
                    chunk = [indent + row.strip() + b"\n" for row in chunk]
            result.extend(chunk)
        if len(result) - before != added:
            raise ValueError(f"{path}: wrong number of added lines")
    result.extend(source[cursor:])
    return b"".join(result)


def prepare(sdk, temp):
    match = re.search(r"^commit\s*=\s*([a-f0-9]{40})\s*$",
                      (THIRD / "byle-sdk.pin").read_text(encoding="utf-8"), re.M)
    root = git(sdk, "rev-parse", "--show-toplevel").decode().strip()
    if Path(root).resolve() != sdk or not match or (
            git(sdk, "rev-parse", "HEAD").decode().strip() != match[1]):
        raise ValueError("expected SDK root at byle-sdk.pin commit")
    entries = read_series()
    baseline = git(sdk, "cat-file", "--batch",
                   data="".join(f"HEAD:{path}\n" for path in entries).encode())
    pending = {}
    for path, (old, new, template) in entries.items():
        header, _, baseline = baseline.partition(b"\n")
        size = int(header.split()[2])
        base, baseline = baseline[:size], baseline[size + 1:]
        original = base.replace(b"\r\n", b"\n")
        if blob(original) != old:
            raise ValueError(f"{path}: patch base differs from pinned SDK")
        target = sdk / path
        if target.resolve() != target or not target.is_file():
            raise ValueError(f"{path}: missing or linked SDK file")
        raw = target.read_bytes()
        current = blob(raw.replace(b"\r\n", b"\n"))
        if current == old:
            pending[path] = raw
        elif current != new:
            raise ValueError(f"{path}: local changes or obsolete patch, use a fresh SDK")
        result = render(path, original, template)
        if blob(result) != new:
            raise ValueError(f"{path}: incorrect patch result")
        shadow = temp / path
        shadow.parent.mkdir(parents=True, exist_ok=True)
        shadow.write_bytes(result)
    return pending, len(entries)


def main(*, verify=False):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, default=Path.cwd())
    if not verify:
        parser.add_argument("--check", action="store_true", help="validate without editing the SDK")
    args = parser.parse_args()
    sdk = args.sdk.resolve()
    try:
        with tempfile.TemporaryDirectory() as folder:
            temp = Path(folder)
            pending, total = prepare(sdk, temp)
            if verify and pending:
                raise ValueError("missing patches for " + ", ".join(pending))
            if not verify and not args.check:
                for path, raw in pending.items():
                    target = sdk / path
                    if target.read_bytes() != raw:
                        raise ValueError(f"{path}: changed during validation")
                    result = (temp / path).read_bytes()
                    if raw.count(b"\r\n") > raw.count(b"\n") // 2:
                        result = result.replace(b"\n", b"\r\n")
                    target.write_bytes(result)
            action = "verified" if verify else ("would update" if args.check else "updated")
            print(f"Byle SDK: {total} files, {action} {total if verify else len(pending)}")
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        print(f"Byle SDK: {exc}", file=sys.stderr)
        return 1
    return 0
