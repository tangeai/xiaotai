"""Read user-selected firmware versions without changing them during builds."""

from __future__ import annotations

from dataclasses import dataclass
from contextlib import contextmanager
import json
from pathlib import Path
import re

try:
    import fcntl
except ImportError:  # Windows
    fcntl = None
    import msvcrt


VERSION_PATTERN = re.compile(
    r"(?P<major>0|[1-9][0-9]*)\."
    r"(?P<minor>0|[1-9][0-9]*)\."
    r"(?P<patch>0|[1-9][0-9]*)"
)

REPO_VERSION_PATTERN = re.compile(
    r"(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})"
    r"(-dev|-rc\.([1-9][0-9]{0,2}))?"
)
REPO_VERSION_MAX = 23
REPO_BUILD_DEV = 0
REPO_BUILD_RELEASE = 1000

# Frozen regression references from ADR 0003. These survive removal of the
# legacy projects and must never allocate, or replace, a 3.0 firmware identity.
BK7258_BASELINES = {
    "lckfb-bk7258": ("2.1.6", 127),
    "mgkfb-bk7258": ("2.1.6", 71),
}


def read_repo_version(root: Path) -> tuple[str, int]:
    """Read the single 3.0 firmware version source at repository root VERSION."""
    path = root / "VERSION"
    text = path.read_bytes().decode("utf-8", errors="replace")
    version = text.strip()
    match = REPO_VERSION_PATTERN.fullmatch(version)
    if text != version + "\n" or not match or len(version) > REPO_VERSION_MAX:
        raise ValueError(
            f"invalid 3.0 firmware version in {path}: expected x.y.z, x.y.z-rc.N, or x.y.z-dev"
        )
    if match.group(4) == "-dev":
        return version, REPO_BUILD_DEV
    if match.group(5):
        return version, int(match.group(5))
    return version, REPO_BUILD_RELEASE


def require_build_identity(identity: str) -> None:
    version, separator, number = identity.partition("+build.")
    FirmwareVersion.parse(version)
    if not separator or not re.fullmatch(r"[1-9][0-9]*", number):
        raise ValueError("packaging requires an allocated +build.N firmware identity")


def read_build_number(project: Path) -> int | None:
    path = project / "BUILD_NUMBER"
    if not path.is_file():
        return None
    value = path.read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"0|[1-9][0-9]*", value):
        raise ValueError(f"invalid build number in {path}")
    return int(value)


def esp_build_version(project: Path, product_version: str) -> str:
    version = str(FirmwareVersion.parse(product_version))
    number = read_build_number(project)
    if number is not None:
        if number < 1:
            raise ValueError("build number has not been allocated; use tools/build.py")
        version += f"+build.{number}"
    if len(version.encode()) > 31:
        raise ValueError("firmware identity exceeds ESP-IDF app descriptor capacity")
    return version


def lock_exclusive(handle, *, blocking: bool = True) -> None:
    """Take an exclusive lock on an open file; BlockingIOError when busy and non-blocking."""
    if fcntl is not None:
        fcntl.flock(handle, fcntl.LOCK_EX | (0 if blocking else fcntl.LOCK_NB))
        return
    handle.seek(0)
    try:
        msvcrt.locking(handle.fileno(), msvcrt.LK_LOCK if blocking else msvcrt.LK_NBLCK, 1)
    except OSError as exc:
        raise BlockingIOError(str(exc)) from exc


@contextmanager
def reserve_esp_build(project: Path, product_version: str):
    """Hold a project lock through compilation; a failed attempt consumes its ID."""
    if not (project / "BUILD_NUMBER").is_file():
        yield product_version
        return
    build_dir = project / "build"
    build_dir.mkdir(exist_ok=True)
    with (build_dir / ".xiaotai-build.lock").open("a") as lock:
        try:
            lock_exclusive(lock, blocking=False)
        except BlockingIOError as exc:
            raise ValueError(f"another build owns {project}") from exc
        number = read_build_number(project) + 1
        version = f"{FirmwareVersion.parse(product_version)}+build.{number}"
        if len(version.encode()) > 31:
            raise ValueError("firmware identity exceeds ESP-IDF app descriptor capacity")
        temporary = project / "BUILD_NUMBER.tmp"
        temporary.write_text(f"{number}\n", encoding="utf-8")
        temporary.replace(project / "BUILD_NUMBER")
        yield version


@dataclass(frozen=True)
class FirmwareVersion:
    major: int
    minor: int
    patch: int

    @classmethod
    def parse(cls, value: str) -> "FirmwareVersion":
        match = VERSION_PATTERN.fullmatch(value)
        if match is None:
            raise ValueError(f"invalid firmware version {value!r}; expected x.y.z")
        return cls(*(int(match.group(name)) for name in ("major", "minor", "patch")))

    def __str__(self) -> str:
        return f"{self.major}.{self.minor}.{self.patch}"


def _has_v2_board_manifest(root: Path, board_id: str) -> bool:
    boards_dir = root / "boards"
    if not boards_dir.is_dir():
        return False
    for manifest in sorted(boards_dir.glob("*/*/board.json")):
        try:
            data = json.loads(manifest.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        if isinstance(data, dict) and data.get("id") == board_id:
            return data.get("schema_version") == 2
    return False


def read_board_version(root: Path, board_id: str) -> FirmwareVersion | str:
    """Return the selected board's current firmware version without modifying files.

    Schema 2 (3.0) boards always resolve their current version from repository
    root VERSION, keeping BK7258_BASELINES strictly as the frozen 2.x migration
    reference. Legacy schema 1 boards continue reading their per-project files.
    """
    projects = {
        "m5stack-cores3-lite":
            "firmware/esp-idf/esp32s3/m5stack-cores3-lite",
        "lckfb-esp32s3":
            "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai",
        "waveshare-esp32p4-touch-lcd-43c-v10":
            "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c",
    }
    if board_id in ("lckfb-bk7258", "mgkfb-bk7258"):
        path = root / f"firmware/beken/bk7258/{board_id}-xiaotai/VERSION.md"
        if path.is_file():
            match = re.search(r"`([^`]+)`", path.read_text(encoding="utf-8"))
            if match is None:
                raise ValueError(f"cannot locate firmware version in {path}")
            return FirmwareVersion.parse(match.group(1))
    if _has_v2_board_manifest(root, board_id):
        return read_repo_version(root)[0]
    if board_id in projects:
        path = root / projects[board_id] / "CMakeLists.txt"
        match = re.search(r'set\(PROJECT_VER\s+"([^"]+)"\)',
                          path.read_text(encoding="utf-8"))
        if match is None:
            raise ValueError(f"cannot locate firmware version in {path}")
        return FirmwareVersion.parse(match.group(1))
    raise ValueError(f"no firmware version source registered for {board_id}")
