"""Publish a verified stable draft and propose its download index update."""

from hashlib import sha256
import json
from pathlib import Path
from re import fullmatch
import subprocess
from tempfile import TemporaryDirectory, TemporaryFile

from firmware.board_registry import load_boards
from firmware.download_index import (
    INDEX_PATHS, REPO, REPO_URL, apply_release, validate_release, verify_downloads, version_key,
)

MAIN = "refs/remotes/origin/main"
GITHUB_REPO = f"github.com/{REPO}"


def run(root, *args):
    return subprocess.check_output(args, cwd=root, text=True).strip()


def api(root, path, *args):
    return json.loads(run(root, "gh", "api", "--hostname", "github.com",
                          f"repos/{REPO}/{path}", *args))


def target(root):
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


def download(root, url):
    # Download anonymously from the same link readers use. curl receives only the
    # canonical URL produced by attachment validation.
    with TemporaryFile(dir=root / ".local") as payload:
        subprocess.run(["curl", "--disable", "--silent", "--show-error", "--fail",
                        "--location", "--proto", "=https", "--proto-redir", "=https",
                        "--max-time", "180", "--", url], stdout=payload, check=True)
        length = payload.tell()
        payload.seek(0)
        digest = sha256()
        for chunk in iter(lambda: payload.read(256 * 1024), b""):
            digest.update(chunk)
        return length, digest.hexdigest()


def pages_at(root, ref):
    return tuple(subprocess.check_output(["git", "show", f"{ref}:{path}"], cwd=root, text=True)
                 for path in INDEX_PATHS)


def open_prs(root, branch):
    return api(root, "pulls", "--method", "GET", "-f", "state=open", "-f", "base=main",
               "-f", f"head={REPO.split('/')[0]}:{branch}")


def sync_pr(root, main, release, boards):
    before = pages_at(root, main)
    after = apply_release(before, release, boards)
    if before == after:
        print("Download indexes already current on origin/main.")
        return

    branch = f"docs/download-index-{release.tag}"
    ref = f"refs/heads/{branch}"
    title = f"Update firmware downloads for {release.tag}"
    previous = run(root, "git", "ls-remote", "--heads", "origin", ref)
    if previous:
        run(root, "git", "fetch", "--no-tags", "origin", ref)
        previous = previous.split("\t", 1)[0]
        changed = run(root, "git", "diff", "--name-only", f"{main}...{previous}").splitlines()
        if (run(root, "git", "show", "-s", "--format=%s", previous) != title
                or set(changed) - set(INDEX_PATHS)):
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
                run(worktree, "git", "push", "origin", f"HEAD:{ref}")
            finally:
                # The disposable worktree may contain an interrupted merge.
                run(root, "git", "worktree", "remove", "--force", str(worktree))

    existing = open_prs(root, branch)
    if existing:
        print(existing[0]["html_url"])
        return
    body = (f"Synchronize the Chinese and English per-board download index for "
            f"[{release.tag}]({REPO_URL}/releases/tag/{release.tag}).\n\n"
            "Checked the published stable release, annotated tag, bilingual firmware identities, "
            "and public BIN byte counts and SHA-256 digests. Host tests and review apply before merge.\n")
    print(create_pr(root, branch, title, body))


def create_pr(root, branch, title, body):
    return subprocess.check_output(
        ["gh", "pr", "create", "--repo", GITHUB_REPO, "--base", "main", "--head", branch,
         "--title", title, "--body-file", "-"], cwd=root, text=True, input=body
    ).strip()


def process_release(root, tag, action, validate_notes):
    version_key(tag)  # Reject an invalid tag before making any external call.
    target(root)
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
    data = api(root, path)
    if action == "publish" and data["id"] != release_id:
        raise ValueError("GitHub returned a different release ID")
    validate_notes(data["body"])
    release = validate_release(tag, data, boards, allow_draft=action == "publish")
    if action == "check":
        before = tuple((root / path).read_text(encoding="utf-8") for path in INDEX_PATHS)
    else:
        before = pages_at(root, main)
    after = apply_release(before, release, boards)

    if data["draft"]:
        api(root, path, "--method", "PATCH", "-F", "draft=false")
        print(f"Published {tag}. If synchronization fails, retry with --sync-download-index {tag}.",
              flush=True)
        published = api(root, f"releases/tags/{tag}")
        validate_notes(published["body"])
        if published["id"] != release_id or validate_release(tag, published, boards) != release:
            raise ValueError("release or attachments changed during publication")

    (root / ".local").mkdir(exist_ok=True)
    verify_downloads(release, lambda url: download(root, url))
    for image in release.images.values():
        print(f"{image.name}  {image.identity}  {image.size} bytes  sha256:{image.digest}")
    if action == "check":
        print("Download indexes already current." if before == after
              else "Both download indexes validated and would be updated.")
    else:
        sync_pr(root, refresh_main(root), release, boards)
