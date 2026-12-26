# SPDX-License-Identifier: MIT
"""Materialize only the pinned, public board services. Never run a user's working copy."""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys

from .openkit import Port


BASE = "aff8e2bd5b144cdeac9b48026d52a76959e431ab"
REPOSITORY = "https://github.com/tangeai/xiaotai-lierda.git"
KIT = Path("examples/NT26FxDx_OpenKit")


def build_env() -> dict[str, str]:
    # A hook or parent worktree may export a repository, alternate index or
    # object store. Neither overlay Git commands nor vendor setup own them.
    local = {
        "GIT_DIR", "GIT_COMMON_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_PREFIX",
        "GIT_OBJECT_DIRECTORY", "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_SHALLOW_FILE",
        "GIT_NAMESPACE", "GIT_INTERNAL_SUPER_PREFIX",
    }
    return {k: v for k, v in os.environ.items() if k not in local}


def git(cwd: Path, *args: str, stdin: bytes | None = None) -> bytes:
    env = {**build_env(), "GIT_TERMINAL_PROMPT": "0", "GIT_NO_REPLACE_OBJECTS": "1",
           "GIT_NO_LAZY_FETCH": "1"}
    return subprocess.run(["git", "-c", "core.autocrlf=false", *args], cwd=cwd,
                          env=env, input=stdin, stdout=subprocess.PIPE, check=True).stdout


def source_checkout(root: Path, scratch: Path) -> Path:
    local = os.environ.get("XIAOTAI_LIERDA_SOURCE")
    if local:
        # Only the specified commit is read, including for an offline build.
        return Path(local).expanduser().resolve(strict=True)
    if (root / ".git").exists():
        # In the main repository the board services normally live in a different
        # history. A missing object is expected, not a failed build.
        kind = git(root, "cat-file", "--batch-check=%(objecttype)", stdin=(BASE + "\n").encode("ascii"))
        if kind.strip() == b"commit":
            return root
    # A release archive or a shallow clone can also lack the pinned commit.
    directory = scratch / "source"
    directory.mkdir()
    git(directory, "init", "--quiet")
    git(directory, "remote", "add", "origin", REPOSITORY)
    git(directory, "fetch", "--depth=1", "--no-tags", "--filter=blob:none", "origin", BASE)
    return directory


def fetch_missing(repo: Path, requested: bytes) -> None:
    """Retry an interrupted object transfer once, without re-fetching local blobs."""
    for attempt in range(2):
        status = git(repo, "cat-file", "--batch-check", stdin=requested).splitlines()
        missing = b"".join(row.split()[0] + b"\n" for row in status if row.endswith(b" missing"))
        if not missing:
            return
        try:
            git(repo, "fetch", "--quiet", "--no-tags", "--no-write-fetch-head",
                "--no-recurse-submodules", "--stdin", REPOSITORY, stdin=missing)
            return
        except subprocess.CalledProcessError:
            if attempt:
                raise
            print("OpenKit: rechecking missing board files before one retry", file=sys.stderr)


def extract(root: Path, scratch: Path, port: Port) -> Path:
    """Build in a private overlay. The pinned setup tool applies and checks its own SDK patch."""
    repo = source_checkout(root, scratch)
    paths = ("tools/setup_sdk.py", "tools/lierda-sdk.patch", KIT.as_posix())
    records = git(repo, "ls-tree", "-rz", BASE, "--", *paths)
    blobs: dict[bytes, list[Path]] = {}
    for raw in records.split(b"\0"):
        if not raw:
            continue
        meta, name = raw.split(b"\t", 1)
        mode, kind, oid = meta.split()
        path = Path(name.decode("utf-8"))
        if path.is_relative_to(KIT):
            top, *rest = path.relative_to(KIT).parts
            if top in ("firmware", "docs") or {"docs", "tests"}.intersection(rest):
                continue
            # The PM SDK setup checks both PM build entries even for a Lite build.
            if top.startswith("TiRTC-") and port.video != top.startswith("TiRTC-EC718HM-"):
                continue
        if kind != b"blob" or mode not in (b"100644", b"100755"):
            raise ValueError(f"unexpected board service entry: {name!r}")
        blobs.setdefault(oid, []).append(path)

    # On a partial clone archive may prefetch the *whole* tree, including
    # videos and release packages. Fetch only the exact objects we will use.
    requested = b"".join(oid + b"\n" for oid in blobs)
    fetch_missing(repo, requested)
    batch = git(repo, "cat-file", "--batch", stdin=requested)
    pos = 0
    dest = scratch / "overlay"
    dest.mkdir()
    for oid, files in blobs.items():
        line = batch.index(b"\n", pos)
        header = batch[pos:line]
        if not header.startswith(oid + b" blob "):
            raise ValueError(f"missing board service object: {files[0]}")
        size = int(header.split()[2])
        data = batch[line + 1:line + 1 + size]
        pos = line + 2 + size
        digest = hashlib.sha1(b"blob %d\0" % size + data, usedforsecurity=False)
        if digest.hexdigest().encode() != oid:
            raise ValueError(f"modified Git object in OpenKit input: {files[0]}")
        for filename in files:
            path = (dest / filename).resolve()
            if not path.is_relative_to(dest) or path.exists():
                raise ValueError(f"unsafe or duplicate OpenKit input: {filename}")
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
    return dest


def index(directory: Path) -> None:
    # setup_sdk uses git ls-files to select its input set.
    git(directory, "init", "--quiet")
    git(directory, "add", "--force", "--", KIT.as_posix())


def install(root: Path, name: str, out: Path) -> None:
    src = root / name
    if src.is_symlink() or not src.resolve().is_relative_to(root):
        raise ValueError(f"unsafe OpenKit input: {name}")
    out.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src, out)
