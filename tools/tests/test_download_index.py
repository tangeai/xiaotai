#!/usr/bin/env python3
"""Regression tests for the publisher's download index synchronization."""
import copy
from contextlib import redirect_stdout
import hashlib
import io
import json
import os
import struct
import subprocess
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

from firmware.board_registry import ID_PATTERN, load_boards
from firmware.download_index import (
    HISTORY_END, HISTORY_START, INDEX_PATHS, REPO_URL, apply_release, read_page,
    validate_release, verify_downloads,
)
from firmware.firmware_version import require_build_identity
from firmware import publish_release
from release_firmware import validate_release_notes

PAYLOAD = b"firmware bytes"
DIGEST = hashlib.sha256(PAYLOAD).hexdigest()


def index_fixture(variant_label, release_label):
    # Publication changes the live pages, so use a fixed pre-release baseline.
    rows = (
        ("lckfb-bk7258", "all-app", "2.1.3", 139),
        ("lckfb-esp32s3", "merged", "2.1.5", 167),
        ("waveshare-esp32p4-touch-lcd-43c-v10", "merged", "2.1.3", 99),
        ("m5stack-cores3-lite", "ili9342c_merged", "2.1.5", 308),
        ("mgkfb-bk7258", "all-app", "2.1.3", 81),
    )
    sections = []
    for board, image, version, build in rows:
        tag = f"v{version}"
        name = f"{tag}_{board}_{image}.bin"
        sections.append(
            f'<a id="{board}"></a>\n\n## {board}\n\n'
            f"| {variant_label} | `{version}+build.{build}` | "
            f"[{name}]({REPO_URL}/releases/download/{tag}/{name}) | "
            f"[{release_label}]({REPO_URL}/releases/tag/{tag}) |\n\n"
        )
    history = "".join(
        f"- [{tag}]({REPO_URL}/releases/tag/{tag})\n"
        for tag in ("v2.1.5", "v2.1.4", "v2.1.3")
    )
    return "".join(sections) + HISTORY_START + history + HISTORY_END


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
        # Publication replays use the catalog as it was before the 2.x handover.
        cls.boards = load_boards(ROOT)
        historical = copy.deepcopy(next(b for b in cls.boards if b.id == "lckfb-szpi-esp32s3"))
        historical.data.update(id="lckfb-esp32s3", status="released")
        cls.boards.append(historical)
        cls.pages = (index_fixture("默认", "发布说明"),
                     index_fixture("Default", "Release notes"))

    def checked(self, data):
        validate_release_notes(data["body"])
        return validate_release(data["tag_name"], data, self.boards)

    def test_publisher_uses_utf8_with_gbk_default(self):
        notes = "发布说明 🚀"
        payload = notes.encode("utf-8")

        def command(args, *, cwd, encoding="gbk", input=None, **kwargs):
            if input is not None:
                self.assertEqual(input.encode(encoding), payload)
                self.assertIn("中文标题", args)
            return payload.decode(encoding)

        with patch.object(subprocess, "check_output", side_effect=command) as output:
            with self.subTest(operation="release"):
                self.assertEqual(publish_release.run(ROOT, "gh", "release", "view"), notes)
            with self.subTest(operation="indexes"):
                self.assertEqual(publish_release.pages_at(ROOT, "main"), (notes,) * len(INDEX_PATHS))
            with self.subTest(operation="body"):
                self.assertEqual(publish_release.create_pr(ROOT, "branch", "中文标题", notes), notes)
                self.assertEqual(output.call_args.kwargs["input"], notes)

    def test_repository_indexes_agree(self):
        chinese, english = (
            read_page((ROOT / path).read_text(encoding="utf-8"), load_boards(ROOT))
            for path in INDEX_PATHS
        )
        self.assertEqual(chinese[1], english[1])
        self.assertEqual({key: row[:3] for key, row in chinese[0].items()},
                         {key: row[:3] for key, row in english[0].items()})

    def test_migrated_singleton_reads_legacy_row_but_never_publishes_that_alias(self):
        boards = copy.deepcopy(self.boards)
        board_id = "m5stack-cores3-lite"
        board = next(b for b in boards if b.id == board_id)
        board.data.update(schema_version=2, variants=[dict(name="default", default=True)])
        page = self.pages[0]
        row = next(line for line in page.splitlines() if "_ili9342c_" in line)
        key = (board_id, "default")
        self.assertIn(key, read_page(page, boards)[0])
        p4 = "waveshare-esp32p4-touch-lcd-43c-v10"
        with self.assertRaisesRegex(ValueError, "invalid or duplicate"):
            read_page(page.replace(f"{p4}_merged", f"{p4}_ili9342c_merged"), boards)
        for invalid in (row.replace("ili9342c", "ili9342e"), row.replace("2.1.5", "3.0.0"),
                        row.replace(board_id, p4),
                        row + "\n" + row.replace("_ili9342c_", "_")):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(ValueError, "invalid or duplicate"):
                read_page(page.replace(row, invalid), boards)
        with self.assertRaisesRegex(ValueError, "unknown or duplicate"):
            validate_release("v2.1.6", release(boards=((board_id, "ili9342c_merged", 319),)), boards)
        with self.assertRaisesRegex(ValueError, "unknown or duplicate"):
            validate_release("v3.0.0", release("v3.0.0", ((board_id, "ili9342c_merged", 320),)), boards)
        current = release("v3.0.0", ((board_id, "merged", 320),))
        pages = apply_release(self.pages, validate_release("v3.0.0", current, boards), boards)
        for updated in pages:
            self.assertEqual(read_page(updated, boards)[0][key][1], f"v3.0.0_{board_id}_merged.bin")
        board.data["status"] = "bring-up"
        with self.assertRaisesRegex(ValueError, "invalid or duplicate"):
            read_page(page, boards)

    def test_retired_anchor_catalog(self):
        path = ROOT / "tools/firmware/legacy_download_anchors.json"
        catalog = json.loads(path.read_text(encoding="utf-8"))
        self.assertIsInstance(catalog, dict)
        self.assertTrue(catalog)
        registered = {board.id for board in self.boards}
        for anchor, entry in catalog.items():
            with self.subTest(anchor=anchor):
                self.assertIsNotNone(ID_PATTERN.fullmatch(anchor))
                self.assertIsInstance(entry, dict)
                self.assertEqual(set(entry), {"board_id", "identity"})
                self.assertIn(entry["board_id"], registered)
                self.assertNotEqual(entry["board_id"], anchor)
                require_build_identity(entry["identity"])

    def retired_s3_index(self):
        # Freeze the last published row independently of the old manifest and live pages.
        successor = copy.deepcopy(next(b for b in self.boards if b.id == "lckfb-szpi-esp32s3"))
        successor.data["status"] = "released"
        name = "v2.1.6_lckfb-esp32s3_merged.bin"
        notes = f"{REPO_URL}/releases/tag/v2.1.6"
        pages = tuple(
            f'<a id="lckfb-esp32s3"></a>\n\n## {title}\n\n'
            f"| ST7789 | `2.1.6+build.180` | [{name}]({REPO_URL}/releases/download/v2.1.6/{name}) "
            f"| [{label}]({notes}) |\n\n{HISTORY_START}- [v2.1.6]({notes})\n{HISTORY_END}"
            for title, label in (("立创", "发布说明"), ("LCKFB", "Release notes"))
        )
        return pages, [successor], successor

    def test_retired_anchor_reads_exact_history_and_survives_new_release(self):
        pages, boards, successor = self.retired_s3_index()
        key = (successor.id, "default")
        for page in pages:
            self.assertEqual(read_page(page, boards)[0][key][:3], (
                "v2.1.6", "v2.1.6_lckfb-esp32s3_merged.bin", "2.1.6+build.180"))
        for tag in ("v2.1.6", "v3.0.0"):
            with self.assertRaisesRegex(ValueError, "unknown or duplicate"):
                validate_release(tag, release(tag, (("lckfb-esp32s3", "merged", 180),)), boards)
        current = validate_release("v3.0.0", release("v3.0.0", ((successor.id, "merged", 181),)), boards)
        updated = apply_release(pages, current, boards)
        for page in updated:
            self.assertIn('<a id="lckfb-esp32s3"></a>', page)
            self.assertEqual(read_page(page, boards)[0][key][1], f"v3.0.0_{successor.id}_merged.bin")
            with self.assertRaisesRegex(ValueError, "invalid or duplicate"):
                read_page(page.replace(successor.id, "lckfb-esp32s3"), boards)
        self.assertEqual(apply_release(updated, current, boards), updated)
        with self.assertRaisesRegex(ValueError, "disagree"):
            apply_release((pages[0], updated[1]), current, boards)

    def test_retired_anchor_rejects_unregistered_rows_and_duplicate_keys(self):
        pages, boards, successor = self.retired_s3_index()
        page = pages[0]
        row = next(line for line in page.splitlines() if "lckfb-esp32s3_merged" in line)
        for invalid in (row.replace("build.180", "build.181"), row.replace("2.1.6", "2.1.7"),
                        row.replace("esp32s3_merged", "esp32s3_default_merged"),
                        row.replace("lckfb-esp32s3", successor.id),
                        row.replace("github.com", "example.org", 1), row.replace("/tag/", "/other/"),
                        row + f'\n<a id="{successor.id}"></a>\n\n## Duplicate\n\n'
                        + row.replace("lckfb-esp32s3", successor.id)):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(ValueError, "invalid or duplicate"):
                read_page(page.replace(row, invalid), boards)
        with self.assertRaises(ValueError):
            read_page(page.replace("lckfb-esp32s3", "other-board"), boards)
        old = copy.deepcopy(successor)
        old.data.update(id="lckfb-esp32s3", status="bring-up")
        with self.assertRaises(ValueError):
            read_page(page, boards + [old])
        for invalid in (dict(schema_version=1), dict(platform="beken"),
                        dict(variants=[dict(name="default", default=True), dict(name="other", default=False)]),
                        dict(variants=[dict(name="other", default=True)])):
            with self.subTest(invalid=invalid), patch.dict(successor.data, invalid), self.assertRaises(ValueError):
                read_page(page, boards)

    def test_archived_row_is_read_only_during_successor_bring_up(self):
        pages, boards, successor = self.retired_s3_index()
        successor.data["status"] = "bring-up"
        old_id = "lckfb-esp32s3"
        self.assertEqual(set(read_page(pages[0], boards)[0]), {(old_id, "default")})
        for board_id in (old_id, successor.id):
            with self.assertRaisesRegex(ValueError, "unknown or duplicate"):
                validate_release("v3.0.0", release("v3.0.0", ((board_id, "merged", 181),)), boards)
        for invalid in (pages[0].replace("build.180", "build.181"),
                        pages[0].replace("2.1.6", "3.0.0"),
                        pages[0].replace(old_id, successor.id)):
            with self.assertRaises(ValueError):
                read_page(invalid, boards)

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
        published = apply_release(self.pages, stable, self.boards)
        same_tag = self.checked(release(boards=(("lckfb-esp32s3", "merged", 171),)))
        with self.assertRaisesRegex(ValueError, "published identity changed"):
            apply_release(published, same_tag, self.boards)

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
        for key, value in (("state", "new"), ("size", True), ("size", 0), ("size", 2**30),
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


    def test_crlf_body_and_false_build_claims(self):
        data = release()
        crlf = dict(data, body=data["body"].replace("\n", "\r\n"))
        self.assertEqual(self.checked(crlf), self.checked(data))
        image = next(iter(self.checked(data).images.values()))
        merged = bytearray(0x10120)
        merged[0x10000:0x10002] = b"\xe9\x01"
        struct.pack_into("<H", merged, 0x1000c, 9)
        struct.pack_into("<I", merged, 0x1001c, 256)
        struct.pack_into("<I", merged, 0x10020, 0xabcd5432)
        merged[0x10030:0x10030 + len(image.identity)] = image.identity.encode()
        merged[0x10050:0x10053] = b"app"
        publish_release.verify_embedded_identity(merged, image, "app")
        with self.assertRaisesRegex(ValueError, "embedded identity"):
            publish_release.verify_embedded_identity(merged, image, "other")
        merged[0x10030 + len(image.identity) - 1] = ord("1")
        with self.assertRaisesRegex(ValueError, "embedded identity"):
            publish_release.verify_embedded_identity(merged, image, "app")

    def test_p4_product_identity_with_separate_factory_updater(self):
        stable = self.checked(release(boards=(
            ("waveshare-esp32p4-touch-lcd-43c-v10", "merged", 102),)))
        image = next(iter(stable.images.values()))
        merged = bytearray(0x20120)
        for slot, name, version in (
            (0x10000, b"xiaotai_c6_upgrade", b"2.0.0-rc.factory1"),
            (0x20000, b"xiaotai_esp32p4", image.identity.encode()),
        ):
            merged[slot:slot + 2] = b"\xe9\x01"
            struct.pack_into("<H", merged, slot + 12, 18)
            struct.pack_into("<I", merged, slot + 28, 256)
            struct.pack_into("<I", merged, slot + 32, 0xabcd5432)
            merged[slot + 48:slot + 48 + len(version)] = version
            merged[slot + 80:slot + 80 + len(name)] = name
        publish_release.verify_embedded_identity(merged, image, "xiaotai_esp32p4")
        with self.assertRaisesRegex(ValueError, "embedded identity"):
            publish_release.verify_embedded_identity(merged[:0x20000], image, "xiaotai_esp32p4")

    def test_bk_identity_across_crc_boundary(self):
        stable = self.checked(release(boards=(("lckfb-bk7258", "all-app", 140),)))
        image = next(iter(stable.images.values()))
        payload = b"\xff" * 29 + image.identity.encode() + b"\x00" + b"\xff" * 32
        encoded = b"".join(payload[i:i + 32] + b"\xaa\xaa"
                           for i in range(0, len(payload), 32))
        publish_release.verify_embedded_identity(encoded, image)
        with self.assertRaisesRegex(ValueError, "embedded identity"):
            publish_release.verify_embedded_identity(encoded.replace(b"140", b"141"), image)

    def test_event_selects_only_matching_stable_publication(self):
        data = release()
        event = {"action": "published", "repository": {"full_name": "tangeai/xiaotai"},
                 "release": data}
        self.assertEqual(publish_release.event_release(event), ("v2.1.6", 123))
        for flag in ("draft", "prerelease"):
            self.assertIsNone(publish_release.event_release(dict(event, release=dict(data, **{flag: True}))))
        for invalid in (
            dict(event, action="edited"),
            dict(event, repository={"full_name": "other/xiaotai"}),
            dict(event, release=dict(data, tag_name="v2.1.6; echo literal")),
            dict(event, release=dict(data, id=True)),
        ):
            with self.assertRaises(ValueError):
                publish_release.event_release(invalid)

    def test_cli_rejects_event_before_running_commands(self):
        with TemporaryDirectory() as temp:
            path = Path(temp) / "event.json"
            path.write_text(json.dumps({"action": "edited"}))
            env = dict(os.environ, GITHUB_EVENT_PATH=str(path))
            result = subprocess.run(
                [sys.executable, str(ROOT / "tools/release_firmware.py"), "--stage-published-release"],
                env=env, capture_output=True, text=True,
            )
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn("release published", result.stderr)

    def test_publish_then_sync_and_retry_without_republishing(self):
        stable = release()
        draft = copy.deepcopy(stable)
        draft.update(draft=True, published_at=None, html_url=f"{REPO_URL}/releases/tag/untagged-fixture")
        draft["assets"][0]["browser_download_url"] = None
        for data in (draft, stable):
            with (
                self.subTest(draft=data["draft"]),
                TemporaryDirectory() as tmp,
                patch.object(publish_release, "verify_origin"),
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
                sync.assert_called_once_with(root, "main", self.checked(stable), self.boards, stage_only=False)

    def test_stage_uses_event_id_and_read_only_check_does_not_push(self):
        data = release()
        for action in ("stage", "check"):
            with (self.subTest(action=action), TemporaryDirectory() as temp,
                  patch.object(publish_release, "verify_origin"),
                  patch.object(publish_release, "verify_tag"),
                  patch.object(publish_release, "load_boards", return_value=self.boards),
                  patch.object(publish_release, "refresh_main", return_value="main"),
                  patch.object(publish_release, "pages_at", return_value=self.pages),
                  patch.object(publish_release, "api", return_value=data) as api,
                  patch.object(publish_release, "download", return_value=(len(PAYLOAD), DIGEST)),
                  patch.object(publish_release, "sync_pr") as sync,
                  redirect_stdout(io.StringIO())):
                root = Path(temp)
                for path, page in zip(INDEX_PATHS, self.pages):
                    (root / path).parent.mkdir(exist_ok=True)
                    (root / path).write_text(page, encoding="utf-8")
                publish_release.process_release(root, data["tag_name"], action, validate_release_notes,
                                                event_id=123 if action == "stage" else None)
                api.assert_called_once_with(root, "releases/tags/v2.1.6")
                if action == "stage":
                    sync.assert_called_once_with(root, "main", self.checked(data), self.boards,
                                                 stage_only=True)
                    pending = copy.deepcopy(data)
                    pending["assets"][0]["digest"] = None
                    api.side_effect = [pending, data]
                    with patch.object(publish_release, "sleep") as delay:
                        publish_release.process_release(root, data["tag_name"], action,
                                                        validate_release_notes, event_id=123)
                    delay.assert_called_once_with(4)
                    api.side_effect = None
                    with self.assertRaisesRegex(ValueError, "different release ID"):
                        publish_release.process_release(root, data["tag_name"], action,
                                                        validate_release_notes, event_id=456)
                else:
                    sync.assert_not_called()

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
            staged = io.StringIO()
            with (patch.object(publish_release, "open_prs", return_value=[]),
                  patch.object(publish_release, "create_pr") as create,
                  redirect_stdout(staged)):
                publish_release.sync_pr(root, main, stable, self.boards, stage_only=True)
                create.assert_not_called()
            self.assertIn(f"/compare/main...{branch}?expand=1", staged.getvalue())
            first = run("ls-remote", "origin", f"refs/heads/{branch}").split()[0]
            with (patch.object(publish_release, "open_prs", return_value=[{"html_url": "example"}]),
                  patch.object(publish_release, "create_pr") as create):
                publish_release.sync_pr(root, main, stable, self.boards)
                self.assertEqual(run("ls-remote", "origin", f"refs/heads/{branch}").split()[0], first)
                (root / "other-file").write_text("A later main change.", encoding="utf-8")
                run("add", "other-file")
                run("commit", "-m", "Advance main")
                main = run("rev-parse", "HEAD")

                # Simulate GitHub's Update branch button on the existing PR.
                run("switch", "-c", "simulate-update-branch", first)
                run("merge", "--no-ff", "main", "-m", "Merge branch main into download index PR")
                merged = run("rev-parse", "HEAD")
                run("push", "origin", f"HEAD:refs/heads/{branch}")
                run("switch", "main")
                publish_release.sync_pr(root, main, stable, self.boards)
                unchanged = run("ls-remote", "origin", f"refs/heads/{branch}").split()[0]
                self.assertEqual(merged, unchanged)

                (root / "other-file").write_text("Another main change.", encoding="utf-8")
                run("add", "other-file")
                run("commit", "-m", "Advance main again")
                main = run("rev-parse", "HEAD")
                publish_release.sync_pr(root, main, stable, self.boards)
                head = run("ls-remote", "origin", f"refs/heads/{branch}").split()[0]
                self.assertNotEqual(head, merged)
                run("merge-base", "--is-ancestor", merged, head)
                run("merge-base", "--is-ancestor", main, head)
                self.assertEqual(run("symbolic-ref", "--short", "HEAD"), "main")
                self.assertEqual(run("diff", "--name-only", f"{main}...{head}").splitlines(),
                                 sorted(INDEX_PATHS))
                create.assert_not_called()

                run("switch", "-c", "unrelated-edit", head)
                (root / "other-file").write_text("Unrelated edits on reserved branch.", encoding="utf-8")
                run("add", "other-file")
                run("commit", "-m", "Unrelated change")
                run("push", "origin", f"HEAD:refs/heads/{branch}")
                run("switch", "main")
                with self.assertRaisesRegex(ValueError, "unexpected content"):
                    publish_release.sync_pr(root, main, stable, self.boards)



if __name__ == "__main__":
    unittest.main()
