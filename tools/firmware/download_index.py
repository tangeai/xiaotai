"""Validate stable GitHub Releases and update the bilingual per-board index."""

from dataclasses import dataclass
from datetime import datetime
import json
from pathlib import Path
from re import DOTALL, escape, finditer, fullmatch, search, sub

from firmware.firmware_version import FirmwareVersion, require_build_identity

REPO = "tangeai/xiaotai"
REPO_URL = f"https://github.com/{REPO}"
INDEX_PATHS = ("docs/downloads.md", "docs/downloads.en.md")
HISTORY_START = "<!-- stable-releases:start -->\n"
HISTORY_END = "<!-- stable-releases:end -->\n"
RELEASE_ROOT = f"{REPO_URL}/releases"
ROW = r"(?m)^\| ([^|\n]+?) \| `([^\n`]+)` \| \[([^\n\]]+)\]\(([^\n)]+)\) \| \[([^\n\]]+)\]\(([^\n)]+)\) \|$"


class PendingReleaseAssets(ValueError):
    """GitHub has yet to finish publishing the uploaded asset metadata."""


@dataclass(frozen=True)
class Image:
    name: str
    url: str
    identity: str
    size: int
    digest: str
    target: str
    project_dir: str


@dataclass(frozen=True)
class Release:
    tag: str
    images: dict[tuple[str, str], Image]


def version_key(tag):
    if not tag.startswith("v"):
        raise ValueError("expected stable release tag vX.Y.Z")
    version = FirmwareVersion.parse(tag[1:])
    return version.major, version.minor, version.patch


def filenames(tag, boards):
    names = {}
    for board in boards:
        if not board.released:
            continue  # Bring-up boards have no release assets.
        image = {"esp-idf": "merged", "beken": "all-app"}[board.data["platform"]]
        for variant in board.data["variants"]:
            name = variant["name"]
            prefix = f"{tag}_{board.id}"
            names[f"{prefix}_{name}_{image}.bin"] = (board.id, name)
            if name == "default" and len(board.data["variants"]) == 1:
                names[f"{prefix}_{image}.bin"] = (board.id, name)
    return names


def release_note_identity(body, name, url, tag, variant, size, digest):
    # Read the board row in each real overview, excluding unrelated version
    # mentions such as comparison baselines, and bind it to the image digest.
    if not isinstance(body, str):
        raise ValueError("release notes must be text")
    body = sub(r"<!--.*?-->", "", body.replace("\r\n", "\n").replace("\r", "\n"), flags=DOTALL)
    chinese, english = body.split("\n## English\n")
    link = f"[{name}]({url})"
    identities = []
    for language, overview in ((chinese, "版本概览"), (english, "Overview")):
        _, heading, overview_text = language.partition(f"\n### {overview}\n")
        if not heading:
            raise ValueError(f"missing release notes overview {overview}")
        overview_text = overview_text.split("\n### ", 1)[0]
        rows = [line.strip("| ").split(" | ") for line in overview_text.splitlines()
                if line.startswith("| ")]
        cells = [cell for row in rows for previous, cell in zip(row, row[1:])
                 if previous == link]
        identity = (fullmatch(r"`([^\n`]+)`(?: · `([a-z0-9-]+)`)?", cells[0])
                    if len(cells) == 1 else None)
        if not identity or identity[2] not in (None, variant):
            raise ValueError(f"missing or invalid embedded identity for {name}")
        require_build_identity(identity[1])
        if identity[1].split("+")[0] != tag[1:]:
            raise ValueError(f"embedded product version differs from the release tag for {name}")
        identities.append(identity[1])
        hash_rows = [line.strip() for line in language.splitlines()
                     if line.strip().startswith((f"| `{name}` | ", f"- `{name}` · "))]
        expected = {f"| `{name}` | {size:,} | `{digest}` |",
                    f"| `{name}` | {size} | `{digest}` |",
                    f"- `{name}` · `{digest}`"}
        if len(hash_rows) != 1 or hash_rows[0] not in expected:
            raise ValueError(f"missing or mismatched checksum for {name}")
    if identities[0] != identities[1]:
        raise ValueError(f"bilingual embedded identities differ for {name}")
    return identities[0]


def validate_release(tag, data, boards, *, allow_draft=False):
    version_key(tag)
    if (type(data["id"]) is not int or data["id"] <= 0 or data["tag_name"] != tag
            or data["name"] != tag or type(data["draft"]) is not bool
            or data["prerelease"] is not False):
        raise ValueError("expected matching stable release metadata")
    if data["draft"]:
        if not allow_draft or data["published_at"] is not None:
            raise ValueError("release is still a draft")
    else:
        if data["html_url"] != f"{RELEASE_ROOT}/tag/{tag}":
            raise ValueError("published release URL does not match its tag")
        published = data["published_at"]
        if not isinstance(published, str) or not fullmatch(
            r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z", published
        ):
            raise ValueError("release has no valid publication timestamp")
        datetime.strptime(published, "%Y-%m-%dT%H:%M:%SZ")
    assets = data["assets"]
    if not isinstance(assets, list):
        raise ValueError("release assets must be a list")
    if not assets:
        raise PendingReleaseAssets("release must include at least one full BIN")
    names = filenames(tag, boards)
    board_by_id = {board.id: board for board in boards}
    images = {}
    for asset in assets:
        name, size, digest = asset["name"], asset["size"], asset["digest"]
        if not isinstance(name, str) or name not in names or names[name] in images:
            raise ValueError("unknown or duplicate firmware attachment")
        url = f"{RELEASE_ROOT}/download/{tag}/{name}"
        if digest is None or asset["state"] == "new":
            raise PendingReleaseAssets(f"GitHub asset upload or digest is pending for {name}")
        # Draft URLs are not public. Validate canonical links against the notes
        # and require GitHub's URLs to agree after publication.
        if ((not data["draft"] and asset["browser_download_url"] != url)
                or asset["state"] != "uploaded" or type(size) is not int
                or size <= 0 or not isinstance(digest, str)
                or not fullmatch(r"sha256:[0-9a-f]{64}", digest)):
            raise ValueError(f"invalid attachment metadata for {name}")
        digest = digest.removeprefix("sha256:")
        key = names[name]
        board = board_by_id[key[0]]
        if size > board.data["resources"]["flash_bytes"]:
            raise ValueError(f"attachment exceeds board flash size for {name}")
        identity = release_note_identity(data["body"], name, url, tag, key[1], size, digest)
        images[key] = Image(name, url, identity, size, digest, board.data["target"], board.project_dir)
    return Release(tag, images)


def verify_downloads(release, read_asset):
    for image in release.images.values():
        if read_asset(image) != (image.size, image.digest):
            raise ValueError(f"public download does not match metadata for {image.name}")


def _esp_singleton(board):
    return (board.data["schema_version"] == 2
            and board.data["variants"] == [{"name": "default", "default": True}]
            and board.data["platform"] == "esp-idf")


def _legacy_row_key(tag, board_id, name, boards):
    """Read 2.x singleton variants from the index, never from a new upload."""
    board = next((b for b in boards if b.id == board_id), None)
    if not board or not board.released or not _esp_singleton(board) or version_key(tag)[0] != 2:
        return None
    catalog = Path(__file__).with_name("legacy_download_variants.json")
    variant = json.loads(catalog.read_text(encoding="utf-8")).get(board_id)
    if variant and name == f"{tag}_{board_id}_{variant}_merged.bin":
        return board_id, "default"
    return None


def _retired_anchors(boards):
    """Only hand an archived row to its successor once that board can publish."""
    registered = {board.id: board for board in boards}
    catalog = Path(__file__).with_name("legacy_download_anchors.json")
    for anchor, entry in json.loads(catalog.read_text(encoding="utf-8")).items():
        successor = registered.get(entry["board_id"])
        if anchor not in registered and successor and _esp_singleton(successor):
            yield anchor, (successor.id if successor.released else anchor, entry["identity"])


def read_page(page, boards):
    rows = {}
    anchors = dict(_retired_anchors(boards))
    expected = {board.id for board in boards if board.released}
    expected.update(board_id for board_id, _ in anchors.values())
    for section in page.split(HISTORY_START, 1)[0].split('<a id="')[1:]:
        anchor = section.split('"></a>', 1)[0]
        board_id, archived_identity = anchors.get(anchor, (anchor, None))
        # Only the first H2 after the anchor belongs to this board.
        section = section.split("\n## ", 2)
        if len(section) >= 2:
            section = section[1]
        else:
            raise ValueError(f"missing download section for {board_id}")
        for row in finditer(ROW, section):
            label, identity, name, url, release_label, release_url = row.groups()
            url_tag = search(r"/releases/download/([^/]+)/", url)
            if not url_tag:
                raise ValueError(f"invalid download row for {board_id}")
            tag = url_tag[1]
            version = version_key(tag)
            require_build_identity(identity)
            key = filenames(tag, boards).get(name)
            if archived_identity:
                # Only the archived row can predate the handover. Later rows use current names.
                if version <= version_key("v" + archived_identity.split("+")[0]):
                    archived = identity == archived_identity and name == f"{tag}_{anchor}_merged.bin"
                    key = (board_id, "default") if archived else None
            elif key is None:
                key = _legacy_row_key(tag, board_id, name, boards)
            if (not key or key[0] != board_id or key in rows or identity.split("+")[0] != tag[1:]
                    or url != f"{RELEASE_ROOT}/download/{tag}/{name}"
                    or release_url != f"{RELEASE_ROOT}/tag/{tag}"):
                raise ValueError(f"invalid or duplicate download row for {board_id}")
            rows[key] = (tag, name, identity, label, release_label, row[0])
    if {key[0] for key in rows} != expected:
        raise ValueError("download page must cover every registered board")
    if page.count(HISTORY_START) != 1 or page.count(HISTORY_END) != 1:
        raise ValueError("expected one stable history section on each download page")
    history = page.split(HISTORY_START)[1].split(HISTORY_END)[0]
    tags = []
    for line in history.splitlines():
        entry = fullmatch(rf"- \[(v[0-9.]+)\]\({escape(RELEASE_ROOT)}/tag/\1\)", line)
        if not entry:
            raise ValueError("invalid stable release history entry")
        tags.append(entry[1])
    if tags != sorted(set(tags), key=version_key, reverse=True):
        raise ValueError("stable release history must be unique and descending")
    return rows, tags


def apply_release(pages, release, boards):
    first, second = (read_page(page, boards) for page in pages)
    if (first[1] != second[1] or
            {key: row[:3] for key, row in first[0].items()} !=
            {key: row[:3] for key, row in second[0].items()}):
        raise ValueError("Chinese and English download pages disagree")
    if set(release.images) - first[0].keys():
        raise ValueError("add the board variant to both download pages before publishing")
    tags = sorted(set(first[1]) | {release.tag}, key=version_key, reverse=True)
    history = "".join(f"- [{tag}]({RELEASE_ROOT}/tag/{tag})\n" for tag in tags)
    updated = []
    for page, (rows, _) in zip(pages, (first, second)):
        for key, image in release.images.items():
            tag, name, identity, label, release_label, original = rows[key]
            if version_key(release.tag) < version_key(tag):
                continue
            if release.tag == tag and (image.name, image.identity) != (name, identity):
                raise ValueError(f"published identity changed for {image.name}")
            if release.tag != tag and int(image.identity.split(".")[-1]) <= int(identity.split(".")[-1]):
                raise ValueError(f"build number must increase for {image.name}")
            replacement = (f"| {label} | `{image.identity}` | [{image.name}]({image.url}) | "
                           f"[{release_label}]({RELEASE_ROOT}/tag/{release.tag}) |")
            page = page.replace(original, replacement, 1)
        before, remaining = page.split(HISTORY_START)
        _, after = remaining.split(HISTORY_END)
        updated.append(before + HISTORY_START + history + HISTORY_END + after)
    return tuple(updated)
