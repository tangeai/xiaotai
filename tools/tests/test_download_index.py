#!/usr/bin/env python3
"""Regression tests for the publisher's download index synchronization."""
import copy
from contextlib import redirect_stdout
import hashlib
import io
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

from firmware.board_registry import load_boards
from firmware.download_index import (
    INDEX_PATHS, REPO_URL, apply_release, validate_release, verify_downloads,
)
from firmware import publish_release
from release_firmware import validate_release_notes

PAYLOAD = b"firmware bytes"
DIGEST = hashlib.sha256(PAYLOAD).hexdigest()


def release(tag="v2.1.6", boards=(("lckfb-esp32s3", "merged", 170),)):
    assets = []
    identities = []
    checksums = []
    for board, image, build in boards:
        name = f"{tag}_{board}_{image}.bin"
        url = f"{REPO_URL}/releases/download/{tag}/{name}"
        assets.append(dict(name=name, browser_download_url=url, state="uploaded",
                           size=len(PAYLOAD), digest=f"sha256:{DIGEST}"))
        identities.append(f"| Board | [{name}]({url}) | `{tag[1:]}+build.{build}` |")
        checksums.append(f"| `{name}` | {len(PAYLOAD)} | `{DIGEST}` |")
    template = (ROOT / ".github/release_notes_template.md").read_text()
    # Keep the actual section structure and replace instructions with fixture content.
    body = "\n".join(line if line.startswith("#") else "Fixture."
                     for line in template.splitlines() if not line.startswith("<!--"))
    for overview in ("版本概览", "Overview"):
        heading = f"### {overview}\n"
        body = body.replace(heading, heading + "\n".join(identities) + "\n")
    for validation in ("验证情况", "Validation"):
        heading = f"### {validation}\n"
        body = body.replace(heading, heading + "\n".join(checksums) + "\n")
    return dict(id=123, tag_name=tag, name=tag, html_url=f"{REPO_URL}/releases/tag/{tag}",
                draft=False, prerelease=False, published_at="2026-12-10T05:25:52Z",
                body=body, assets=assets)


class DownloadIndexTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.boards = load_boards(ROOT)
        cls.pages = tuple((ROOT / path).read_text() for path in INDEX_PATHS)

    def checked(self, data):
        validate_release_notes(data["body"])
        return validate_release(data["tag_name"], data, self.boards)

    def test_partial_release_and_idempotent_rerun(self):
        stable = self.checked(release())
        pages = apply_release(self.pages, stable, self.boards)
        for before, after in zip(self.pages, pages):
            self.assertIn("2.1.6+build.170", after)
            self.assertIn(f"{REPO_URL}/releases/tag/v2.1.6", after)
            self.assertEqual(before.count("v2.1.3_"), after.count("v2.1.3_"))
            self.assertEqual(before.count("v2.1.5_m5stack-"), after.count("v2.1.5_m5stack-"))
            self.assertIn(f"{REPO_URL}/releases/tag/v2.1.5", after)
        self.assertEqual(pages, apply_release(pages, stable, self.boards))

    def test_old_replay_can_fill_history_and_update_only_older_boards(self):
        stable = self.checked(release("v2.1.4", (("lckfb-esp32s3", "merged", 133),
                                                  ("lckfb-bk7258", "all-app", 140))))
        pages = apply_release(self.pages, stable, self.boards)
        for page in pages:
            self.assertIn("2.1.5+build.167", page)
            self.assertIn("2.1.4+build.140", page)
            self.assertNotIn("2.1.4+build.133", page)
        older = self.checked(release("v2.0.99"))
        for page in apply_release(pages, older, self.boards):
            self.assertIn(f"{REPO_URL}/releases/tag/v2.0.99", page)
            self.assertNotIn("2.0.99+build.170", page)

    def test_bilingual_drift_and_same_tag_replacement_rejected(self):
        stable = self.checked(release())
        inconsistent = (self.pages[0], self.pages[1].replace("build.167", "build.168"))
        with self.assertRaises(ValueError):
            apply_release(inconsistent, stable, self.boards)
        same_tag = self.checked(release("v2.1.5"))
        with self.assertRaises(ValueError):
            apply_release(self.pages, same_tag, self.boards)

    def test_newer_release_cannot_roll_back_build_number(self):
        with self.assertRaisesRegex(ValueError, "build number"):
            apply_release(self.pages, self.checked(release(
                "v2.1.6", (("lckfb-esp32s3", "merged", 166),))), self.boards)

    def test_invalid_release_metadata(self):
        original = release()
        for key, value in (("draft", True), ("prerelease", True), ("draft", 0),
                           ("published_at", None), ("published_at", "2026-02-30T00:00:00Z"),
                           ("name", "wrong"), ("assets", []), ("html_url", "https://example.org")):
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                self.checked(dict(original, **{key: value}))
        for key, value in (("state", "new"), ("size", True), ("size", 0),
                           ("name", "v2.1.6_unregistered_merged.bin"),
                           ("name", "v2.1.5_lckfb-esp32s3_merged.bin"),
                           ("browser_download_url", "https://example.org"),
                           ("digest", "sha256:" + "a" * 64)):
            data = copy.deepcopy(original)
            data["assets"][0][key] = value
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                self.checked(data)
        with self.assertRaises(ValueError):
            self.checked(release("v2.1.6-beta.1"))
        with self.assertRaises(ValueError):
            validate_release("v2.1.6; touch unexpected", original, self.boards)
        with self.assertRaises(ValueError):
            self.checked(dict(original, assets=original["assets"] * 2))

    def test_release_notes_must_agree_on_exact_firmware(self):
        original = release()
        for body in (
            original["body"].replace("+build.170", "+build.171", 1),
            original["body"].replace("2.1.6+build.170", "2.1.5+build.170"),
            original["body"].replace("+build.170", ""),
            original["body"].replace(DIGEST, "a" * 64, 1),
        ):
            with self.assertRaises(ValueError):
                self.checked(dict(original, body=body))

    def test_public_bytes_checked_against_metadata(self):
        stable = self.checked(release())
        verify_downloads(stable, lambda _: (len(PAYLOAD), DIGEST))
        for actual in ((len(PAYLOAD) + 1, DIGEST), (len(PAYLOAD), "a" * 64)):
            with self.assertRaises(ValueError):
                verify_downloads(stable, lambda _: actual)


    def test_publish_then_sync_and_retry_without_republishing(self):
        stable = release()
        draft = copy.deepcopy(stable)
        draft.update(draft=True, published_at=None, html_url=f"{REPO_URL}/releases/tag/untagged-fixture")
        draft["assets"][0]["browser_download_url"] = None
        for data in (draft, stable):
            with (
                self.subTest(draft=data["draft"]),
                TemporaryDirectory() as tmp,
                patch.object(publish_release, "target"),
                patch.object(publish_release, "verify_tag"),
                patch.object(publish_release, "load_boards", return_value=self.boards),
                patch.object(publish_release, "run", return_value='{"databaseId": 123}'),
                patch.object(publish_release, "refresh_main", return_value="main"),
                patch.object(publish_release, "pages_at", return_value=self.pages),
                patch.object(publish_release, "api", side_effect=[data, stable, stable]) as api,
                patch.object(publish_release, "download", return_value=(len(PAYLOAD), DIGEST)),
                patch.object(publish_release, "sync_pr") as sync,
                redirect_stdout(io.StringIO()),
            ):
                root = Path(tmp)
                publish_release.process_release(root, stable["tag_name"], "publish", validate_release_notes)
                if data["draft"]:
                    self.assertEqual(api.call_count, 3)
                    self.assertEqual(api.call_args_list[1].args,
                                     (root, "releases/123", "--method", "PATCH", "-F", "draft=false"))
                else:
                    self.assertEqual(api.call_count, 1)
                sync.assert_called_once_with(root, "main", self.checked(stable), self.boards)

    def test_git_pr_branch_is_reused_and_regenerated_from_new_main(self):
        stable = self.checked(release())
        branch = f"docs/download-index-{stable.tag}"
        with TemporaryDirectory() as temp, redirect_stdout(io.StringIO()):
            root = Path(temp) / "checkout"
            bare = Path(temp) / "remote.git"
            root.mkdir()
            (root / ".local").mkdir()
            def run(*args):
                return publish_release.run(root, "git", *args)

            run("init", "--bare", "-b", "main", str(bare))
            run("init", "-b", "main")
            run("config", "user.name", "Index tests")
            run("config", "user.email", "index-tests@example.org")
            run("config", "commit.gpgsign", "false")
            run("config", "core.hooksPath", str(root / ".local/no-hooks"))
            run("remote", "add", "origin", str(bare))
            for path, page in zip(INDEX_PATHS, self.pages):
                (root / path).parent.mkdir(exist_ok=True)
                (root / path).write_text(page, encoding="utf-8")
            run("add", "--", *INDEX_PATHS)
            run("commit", "-m", "Initial indexes")
            run("push", "origin", "main")
            main = run("rev-parse", "HEAD")
            with (patch.object(publish_release, "open_prs", side_effect=[
                    [], [{"html_url": "example"}], [{"html_url": "example"}]]),
                  patch.object(publish_release, "create_pr", return_value="example") as create):
                publish_release.sync_pr(root, main, stable, self.boards)
                first = run("ls-remote", "origin", f"refs/heads/{branch}").split()[0]
                publish_release.sync_pr(root, main, stable, self.boards)
                self.assertEqual(run("ls-remote", "origin", f"refs/heads/{branch}").split()[0], first)
                (root / "other-file").write_text("A later main change.", encoding="utf-8")
                run("add", "other-file")
                run("commit", "-m", "Advance main")
                main = run("rev-parse", "HEAD")
                branch_name = run("symbolic-ref", "--short", "HEAD")
                publish_release.sync_pr(root, main, stable, self.boards)
                head = run("ls-remote", "origin", f"refs/heads/{branch}").split()[0]
                self.assertNotEqual(head, first)
                run("merge-base", "--is-ancestor", first, head)
                run("merge-base", "--is-ancestor", main, head)
                self.assertEqual(run("symbolic-ref", "--short", "HEAD"), branch_name)
                self.assertEqual(run("diff", "--name-only", f"{main}...{head}").splitlines(),
                                 sorted(INDEX_PATHS))
                create.assert_called_once()


if __name__ == "__main__":
    unittest.main()
