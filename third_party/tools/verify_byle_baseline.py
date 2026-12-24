# SPDX-License-Identifier: MIT
"""Replay the pinned Build 31 templates in a disposable SDK clone (Python 3.11+)."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

PIN = Path(__file__).resolve().parents[1] / "byle-sdk.pin"


def require(ok, message):
    if not ok:
        raise ValueError(message)


def git(repo, *args):
    return subprocess.check_output(["git", "-C", repo, *args])


def snapshot(source, dest, pin):
    """Only run a private copy of the 14 pinned inputs, never a checkout's other code."""
    names = ["byle-sdk.pin", "tools/apply_byle_patches.py", "tools/check_byle_patches.py",
             "tools/byle_patchset.py", "patches/series"]
    names += ["patches/" + p.name for p in (source / "patches").glob("*.patch.in")]
    require(len(names) == 14, "expected nine Build 31 templates")
    digest = hashlib.sha256()
    for name in sorted(names):
        data = (source / name).read_bytes().replace(b"\r\n", b"\n")
        digest.update(f"{hashlib.sha256(data).hexdigest()}  {name}\n".encode("ascii"))
        path = dest / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    require(digest.hexdigest() == pin["reference_sha256"],
            "expected Build 31 inputs from " + pin["build31"])


def archive_sha256(repo, commit):
    with subprocess.Popen(["git", "-C", repo, "-c", "tar.umask=0002", "archive",
                           "--format=tar", commit], stdout=subprocess.PIPE) as proc:
        digest = hashlib.file_digest(proc.stdout, "sha256").hexdigest()
        require(proc.wait() == 0, "cannot read SDK archive")
    return digest


def changes(repo):
    files = git(repo, "diff", "--name-only", "-z", "HEAD").split(b"\0")
    return {p: hashlib.sha256((repo / os.fsdecode(p)).read_bytes()).digest()
            for p in files if p}


def replay(source, reference, temp):
    pin = json.loads(PIN.read_text(encoding="utf-8"))
    commit = pin["commit"]
    require(git(source, "rev-parse", "HEAD").decode().strip() == commit,
            "expected SDK HEAD " + commit)
    tools = temp / "third_party" / "tools"
    snapshot(reference / "third_party", tools.parent, pin)
    sdk = temp / "sdk"
    git(temp, "clone", "--quiet", "--shared", "--no-checkout", "--no-tags",
        "-c", "core.autocrlf=false", "--", source, sdk)
    require(archive_sha256(sdk, commit) == pin["archive_sha256"], "SDK archive SHA-256 mismatch")
    print("SDK archive and Build 31 inputs verified")

    def run(*args, verify=False, reject=False):
        script = "check_byle_patches.py" if verify else "apply_byle_patches.py"
        result = subprocess.run([sys.executable, "-E", "-s", "-B", tools / script,
                                 "--sdk", sdk, *args], cwd=temp, capture_output=True)
        if reject:
            require(result.returncode == 1 and b"expected SDK root at byle-sdk.pin commit"
                    in result.stderr, "wrong SDK baseline was not rejected as expected")
            print("Wrong baseline rejected")
        else:
            require(result.returncode == 0, result.stderr.decode(errors="replace"))
            print(result.stdout.decode().strip())

    # The vendor tree may have local edits. Only check out commits in our scratch clone.
    git(sdk, "checkout", "--quiet", "--detach", commit + "^")
    run(reject=True)
    require(not git(sdk, "status", "--porcelain"), "wrong baseline modified")
    git(sdk, "checkout", "--quiet", "--detach", commit)
    run("--check")
    require(not git(sdk, "status", "--porcelain"), "dry run modified SDK")
    run()
    first = changes(sdk)
    require(len(first) == 25, "expected 25 changed SDK files")
    run()
    require(changes(sdk) == first, "replaying patches changed SDK contents")
    run(verify=True)
    print("PASS: 25 files, second pass byte-identical")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True, help="SDK Git checkout including HEAD^")
    parser.add_argument("--reference", type=Path, required=True, help="Build 31 checkout root")
    args = parser.parse_args()
    # Do not redirect scratch Git commands to a repository inherited from a hook.
    for key in list(os.environ):
        if key.startswith("GIT_"):
            del os.environ[key]
    os.environ["GIT_NO_REPLACE_OBJECTS"] = "1"
    with tempfile.TemporaryDirectory(prefix="byle-") as scratch:
        replay(args.sdk.resolve(), args.reference.resolve(), Path(scratch).resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(f"SDK verification failed: {exc}")
