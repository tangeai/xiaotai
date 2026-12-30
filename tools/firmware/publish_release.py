"""Publish a verified stable draft and propose its download index update."""

from hashlib import sha256
import json
from pathlib import Path
from re import findall, fullmatch, search
from struct import unpack_from
import subprocess
from tempfile import TemporaryDirectory
from time import sleep

from firmware.board_registry import load_boards
from firmware.esp_image_identity import CHIP_IDS
from firmware.download_index import (
    INDEX_PATHS, REPO, REPO_URL, PendingReleaseAssets, apply_release, validate_release,
    verify_downloads, version_key,
)

MAIN = "refs/remotes/origin/main"
GITHUB_REPO = f"github.com/{REPO}"


def run(root, *args):
    return subprocess.check_output(args, cwd=root, encoding="utf-8").strip()


def api(root, path, *args):
    return json.loads(run(root, "gh", "api", "--hostname", "github.com",
                          f"repos/{REPO}/{path}", *args))


def verify_origin(root):
    allowed = {f"{REPO_URL}.git", REPO_URL, f"git@github.com:{REPO}.git",
               f"ssh://git@github.com/{REPO}.git"}
    for options in (("--all",), ("--all", "--push")):
        urls = run(root, "git", "remote", "get-url", *options, "origin").splitlines()
        if len(urls) != 1 or urls[0] not in allowed:
            raise ValueError(f"origin must point to {REPO}")


def refresh_main(root):
    run(root, "git", "fetch", "--no-tags", "origin", f"+refs/heads/main:{MAIN}")
    return run(root, "git", "rev-parse", MAIN)


def verify_tag(root, tag, main):
    ref = f"refs/tags/{tag}"
    output = run(root, "git", "ls-remote", "origin", ref, ref + "^{}")
    refs = dict(line.split("\t")[::-1] for line in output.splitlines())
    commit = refs.get(ref + "^{}", "")
    if ref not in refs or not fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError(f"{tag} must be an annotated tag on origin")
    try:
        run(root, "git", "merge-base", "--is-ancestor", commit, main)
    except subprocess.CalledProcessError as exc:
        raise ValueError(f"{tag} does not point to a commit reachable from origin/main") from exc


def verify_embedded_identity(payload, image, project=None):
    if image.target in CHIP_IDS:
        versions = set()
        # ESP-IDF aligns app partitions to 64 KiB. Check the native first-segment
        # app descriptor at each such offset, including factory and OTA slots.
        # P4 may also ship the separate C6 updater in its factory slot.
        for offset in range(0x10000, len(payload) - 287, 0x10000):
            if (payload[offset] == 0xe9 and 1 <= payload[offset + 1] <= 16
                    and unpack_from("<H", payload, offset + 12)[0] == CHIP_IDS[image.target]
                    and unpack_from("<I", payload, offset + 28)[0] >= 256
                    and unpack_from("<I", payload, offset + 32)[0] == 0xabcd5432):
                name, version = (
                    bytes(payload[offset + pos:offset + pos + 32]).split(b"\0", 1)[0]
                    for pos in (80, 48)
                )
                if image.target == "esp32p4" and name == b"xiaotai_c6_upgrade":
                    continue
                versions.add((name, version))
        expected = {(project.encode("ascii"), image.identity.encode("ascii"))}
    else:
        # The supported BK7258 all-app layouts align each code region to 68 KiB
        # and append two CRC bytes per 32 bytes of linked payload.
        decoded = b"".join(payload[offset:offset + 32] for offset in range(0, len(payload), 34))
        versions = set(findall(rb"(?<![0-9.])[0-9]+\.[0-9]+\.[0-9]+\+build\.[0-9]+(?=\x00)", decoded))
        expected = {image.identity.encode("ascii")}
    if versions != expected:
        raise ValueError(f"embedded identity does not match release notes for {image.name}")


def download(root, image):
    # Download anonymously from the same canonical link readers use.
    with TemporaryDirectory(prefix="release-bin-", dir=root / ".local") as temporary:
        payload = Path(temporary) / "firmware.bin"
        subprocess.run(["curl", "--disable", "--silent", "--show-error", "--fail",
                        "--location", "--proto", "=https", "--proto-redir", "=https",
                        "--max-time", "120", "--retry", "2", "--retry-max-time", "180",
                        "--retry-delay", "2", "--retry-all-errors", "--max-filesize",
                        str(image.size), "--output", str(payload), "--", image.url], check=True)
        data = payload.read_bytes()
        length, digest = len(data), sha256(data).hexdigest()
    if (length, digest) == (image.size, image.digest):
        project = None
        if image.target in CHIP_IDS:
            cmake = (root / image.project_dir / "CMakeLists.txt").read_text(encoding="utf-8")
            match = search(r"(?m)^project\(([a-zA-Z0-9_]+)\)", cmake)
            if not match:
                raise ValueError(f"ESP project name unavailable for {image.name}")
            project = match[1]
        verify_embedded_identity(data, image, project)
    return length, digest


def pages_at(root, ref):
    return tuple(subprocess.check_output(["git", "show", f"{ref}:{path}"],
                                         cwd=root, encoding="utf-8")
                 for path in INDEX_PATHS)


def open_prs(root, branch):
    return api(root, "pulls", "--method", "GET", "-f", "state=open", "-f", "base=main",
               "-f", f"head={REPO.split('/')[0]}:{branch}")


def sync_pr(root, main, release, boards, *, stage_only=False, retry_push=True):
    before = pages_at(root, main)
    after = apply_release(before, release, boards)
    if before == after:
        print("Download indexes already current on origin/main.")
        return

    branch = f"docs/download-index-{release.tag}"
    ref = f"refs/heads/{branch}"
    title = f"Update firmware downloads for {release.tag}"
    if stage_only:
        # Updating an open PR using GITHUB_TOKEN does not give the normal PR CI
        # path. Leave publisher-owned refreshes to the authenticated CLI.
        existing = open_prs(root, branch)
        if existing:
            print(f"Download index PR: {existing[0]['html_url']}")
            return
    previous = run(root, "git", "ls-remote", "--heads", "origin", ref)
    if previous:
        run(root, "git", "fetch", "--no-tags", "origin", ref)
        previous = previous.split("\t", 1)[0]
        changed = run(root, "git", "diff", "--name-only", f"{main}...{previous}").splitlines()
        subjects = run(root, "git", "log", "--no-merges", "--format=%s",
                       f"{main}..{previous}").splitlines()
        if not subjects or set(subjects) != {title} or set(changed) - set(INDEX_PATHS):
            raise ValueError(f"unexpected content on existing branch {branch}")
    if not previous or pages_at(root, previous) != after or subprocess.run(
        ["git", "merge-base", "--is-ancestor", main, previous], cwd=root
    ).returncode != 0:
        with TemporaryDirectory(prefix="download-index-", dir=root / ".local") as temp:
            worktree = Path(temp) / "pr"
            run(root, "git", "worktree", "add", "--detach", str(worktree), main)
            try:
                if previous and previous != main:
                    # Keep the existing PR head as an ancestor, regenerating the
                    # entire index from main so retries never overwrite newer rows.
                    run(worktree, "git", "merge", "--no-commit", "--no-ff", "-s", "ours", previous)
                for path, content in zip(INDEX_PATHS, after):
                    (worktree / path).write_text(content, encoding="utf-8")
                run(worktree, "git", "add", "--", *INDEX_PATHS)
                run(worktree, "git", "diff", "--cached", "--check")
                run(worktree, "git", "commit", "-m", title)
                try:
                    run(worktree, "git", "push", "origin", f"HEAD:{ref}")
                except subprocess.CalledProcessError:
                    current = run(root, "git", "ls-remote", "--heads", "origin", ref).split()
                    current = current[0] if current else ""
                    if not retry_push or current == previous:
                        raise
                    return sync_pr(root, refresh_main(root), release, boards,
                                   stage_only=stage_only, retry_push=False)
            finally:
                # The disposable worktree may contain an interrupted merge.
                run(root, "git", "worktree", "remove", "--force", str(worktree))

    if stage_only:
        print(f"[Open the protected download index PR]({REPO_URL}/compare/main...{branch}?expand=1)")
        return
    existing = open_prs(root, branch)
    if existing:
        print(existing[0]["html_url"])
        return
    body = (f"Synchronize the Chinese and English per-board download index for "
            f"[{release.tag}]({REPO_URL}/releases/tag/{release.tag}).\n\n"
            "Checked the published stable release, annotated tag, bilingual firmware identities, "
            "and public BIN byte counts and SHA-256 digests. Host tests and review apply before merge.\n")
    try:
        print(create_pr(root, branch, title, body))
    except subprocess.CalledProcessError:
        existing = open_prs(root, branch)
        if not existing:
            raise
        print(existing[0]["html_url"])


def create_pr(root, branch, title, body):
    return subprocess.check_output(
        ["gh", "pr", "create", "--repo", GITHUB_REPO, "--base", "main", "--head", branch,
         "--title", title, "--body-file", "-"], cwd=root, encoding="utf-8", input=body
    ).strip()


def event_release(event):
    if (not isinstance(event, dict) or not isinstance(event.get("repository"), dict)
            or event.get("action") != "published" or event["repository"].get("full_name") != REPO):
        raise ValueError("expected a release published event from the firmware repository")
    data = event["release"]
    if type(data["draft"]) is not bool or type(data["prerelease"]) is not bool:
        raise ValueError("invalid release event flags")
    if data["draft"] or data["prerelease"]:
        return None
    version_key(data["tag_name"])
    if type(data["id"]) is not int or data["id"] <= 0:
        raise ValueError("invalid release event ID")
    return data["tag_name"], data["id"]


def process_release(root, tag, action, validate_notes, *, event_id=None):
    version_key(tag)  # Reject an invalid tag before making any external call.
    verify_origin(root)
    main = refresh_main(root)
    verify_tag(root, tag, main)
    boards = load_boards(root)
    if action == "publish":
        # GitHub's by-tag REST endpoint is for published releases. Resolve the
        # existing draft by its numeric ID with authenticated gh first.
        release_id = json.loads(run(root, "gh", "release", "view", tag, "--repo", GITHUB_REPO,
                                    "--json", "databaseId"))["databaseId"]
        if type(release_id) is not int or release_id <= 0:
            raise ValueError("GitHub did not return a valid release ID")
        path = f"releases/{release_id}"
    else:
        path = f"releases/tags/{tag}"
    expected_id = release_id if action == "publish" else event_id
    attempts = (0, 4, 10, 20) if action == "stage" else (0,)
    for attempt, delay in enumerate(attempts, 1):
        if delay:
            sleep(delay)
        data = api(root, path)
        if expected_id is not None and data["id"] != expected_id:
            raise ValueError("GitHub returned a different release ID")
        validate_notes(data["body"])
        try:
            release = validate_release(tag, data, boards, allow_draft=action == "publish")
            break
        except PendingReleaseAssets:
            if attempt == len(attempts):
                raise
    if action == "check":
        before = tuple((root / path).read_text(encoding="utf-8") for path in INDEX_PATHS)
    else:
        before = pages_at(root, main)
    after = apply_release(before, release, boards)

    if data["draft"]:
        api(root, path, "--method", "PATCH", "-F", "draft=false")
        print(f"Published {tag}. If synchronization fails, retry with --sync-download-index {tag}.",
              flush=True)
        published = api(root, path)
        validate_notes(published["body"])
        if published["id"] != release_id or validate_release(tag, published, boards) != release:
            raise ValueError("release or attachments changed during publication")

    (root / ".local").mkdir(exist_ok=True)
    verify_downloads(release, lambda image: download(root, image))
    for image in release.images.values():
        print(f"{image.name}  {image.identity}  {image.size} bytes  sha256:{image.digest}")
    if action == "check":
        print("Download indexes already current." if before == after
              else "Both download indexes validated and would be updated.")
    else:
        sync_pr(root, refresh_main(root), release, boards, stage_only=action == "stage")
