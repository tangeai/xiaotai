#!/usr/bin/env python3
"""Validate P4 prebuilt TiRTC archives (SHA-256, RISC-V ISA, newlib) and 43C v2 manifest."""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import generate_3_0_config as gen  # noqa: E402

MIN_P4_REV_LT3_ESP_VIDEO = (2, 6, 0)
MIN_P4_REV_LT3_ESP_IPA = (2, 5, 0)


def _parse_semver(text: str) -> tuple[int, int, int] | None:
    match = re.search(r"(\d+)\.(\d+)\.(\d+)", text)
    if not match:
        return None
    return tuple(int(part) for part in match.groups())


def _parse_component_manifest_version(manifest_text: str, component: str) -> str | None:
    lines = manifest_text.splitlines()
    for idx, line in enumerate(lines):
        stripped = line.lstrip()
        if not stripped or stripped.startswith("#"):
            continue
        indent = len(line) - len(stripped)
        inline = re.match(rf"^{re.escape(component)}\s*:\s*(.*)$", stripped)
        if not inline:
            continue
        value = inline.group(1).split("#", 1)[0].strip()
        if value:
            return value.strip("'\"")
        for child in lines[idx + 1 :]:
            child_stripped = child.lstrip()
            if not child_stripped or child_stripped.startswith("#"):
                continue
            child_indent = len(child) - len(child_stripped)
            if child_indent <= indent:
                break
            ver_match = re.match(r"^version\s*:\s*(.+)$", child_stripped)
            if ver_match:
                return ver_match.group(1).split("#", 1)[0].strip().strip("'\"")
    return None


def _parse_lock_versions(lock_text: str) -> dict[str, str]:
    locked_versions: dict[str, str] = {}
    current = None
    in_deps = False
    for line in lock_text.splitlines():
        if line == "dependencies:":
            in_deps = True
            continue
        if in_deps and line and not line.startswith(" "):
            break
        if not in_deps:
            continue
        pkg_match = re.match(r"^  ([^:\s]+):$", line)
        if pkg_match:
            current = pkg_match.group(1)
            continue
        ver_match = re.match(r"^    version:\s*['\"]?([^'\"\s]+)['\"]?$", line)
        if current and ver_match:
            locked_versions[current] = ver_match.group(1)
    return locked_versions


def _board_has_camera(board: dict) -> bool:
    peripherals = board.get("peripherals")
    if isinstance(peripherals, dict) and "camera" in peripherals:
        cam = peripherals["camera"]
        if isinstance(cam, dict):
            return cam.get("presence") != "absent"
        return bool(cam)
    caps = board.get("capabilities")
    if isinstance(caps, list) and any(
        isinstance(c, str) and (c == "camera" or c.startswith("camera-"))
        for c in caps
    ):
        return True
    wiring = board.get("wiring")
    if isinstance(wiring, dict):
        devices = wiring.get("devices")
        if isinstance(devices, dict) and devices.get("camera"):
            return True
    return False


def _resolve_p4_profile_dir(root: Path, board: dict) -> Path | None:
    candidates: list[Path] = []
    project_dir = board.get("project_dir")
    if isinstance(project_dir, str) and project_dir and project_dir != "firmware/esp-idf/app":
        candidates.append(root / project_dir)
    profile_rel = gen.ESP_IDF_PROFILES.get("esp32p4")
    if profile_rel:
        candidates.append(root / "firmware/esp-idf" / profile_rel)
    candidates.extend([
        root / "firmware/esp-idf/common/chips/esp32p4",
        root / "firmware/esp-idf/esp32p4/waveshare-p4-xiaotai",
    ])
    seen: set[Path] = set()
    for candidate in candidates:
        if candidate in seen:
            continue
        seen.add(candidate)
        if (candidate / "main/idf_component.yml").is_file():
            return candidate
    return None


def _check_p4_rev_lt3_camera_components(root: Path) -> tuple[list[str], list[str]]:
    """Scan all boards/**/board.json and enforce esp_video/esp_ipa minimums for P4 rev < 3.0 camera boards."""
    checked: list[str] = []
    errors: list[str] = []
    for board_path in sorted((root / "boards").glob("**/board.json")):
        board = json.loads(board_path.read_text(encoding="utf-8"))
        if board.get("target") != "esp32p4":
            continue
        p4 = (board.get("wiring") or {}).get("p4") or {}
        rev_min = p4.get("revision_min")
        if not isinstance(rev_min, int) or rev_min >= 300:
            continue
        if not _board_has_camera(board):
            continue
        board_id = board.get("id", str(board_path.relative_to(root)))
        checked.append(board_id)
        profile = _resolve_p4_profile_dir(root, board)
        if profile is None:
            errors.append(f"{board_id}: missing esp32p4 chip profile main/idf_component.yml")
            continue
        manifest_path = profile / "main/idf_component.yml"
        video_spec = _parse_component_manifest_version(
            manifest_path.read_text(encoding="utf-8"), "espressif/esp_video"
        )
        video_ver = _parse_semver(video_spec or "")
        if not video_spec or video_ver is None or video_ver < MIN_P4_REV_LT3_ESP_VIDEO or video_spec.startswith("<"):
            errors.append(
                f"{board_id}: esp32p4 revision_min={rev_min} (< 300) with camera requires "
                f"espressif/esp_video >= 2.6.0 in {manifest_path.relative_to(root)}, got {video_spec!r}"
            )
        lock_path = profile / "dependencies.lock"
        if lock_path.is_file():
            locked = _parse_lock_versions(lock_path.read_text(encoding="utf-8"))
            ipa_spec = locked.get("espressif/esp_ipa")
            ipa_ver = _parse_semver(ipa_spec or "")
            if ipa_ver is None or ipa_ver < MIN_P4_REV_LT3_ESP_IPA:
                errors.append(
                    f"{board_id}: esp32p4 revision_min={rev_min} (< 300) with camera requires "
                    f"espressif/esp_ipa >= 2.5.0 in {lock_path.relative_to(root)}, got {ipa_spec!r}"
                )
    return checked, errors

PACKAGES = ROOT / "platforms/esp-idf/third_party/tirtc/esp32p4"
EXPECTED_ARCHIVES = (
    (
        "rev-lt3-idf6.1.1",
        False,
        "6e3f319e83681be976d3bbb626f3a394878b6161af3a99be8a54f2011059523d",
    ),
    (
        "rev-ge3-idf6.1.1",
        True,
        "a69998af384df2a8037c5b01ab46639ab47def42ca737007444bcfb393cbe68a",
    ),
)


class P4SdkLinkTest(unittest.TestCase):
    def test_p4_tirtc_archives_match_sha256_riscv_isa_and_newlib_contract(self):
        for profile, needs_b, expected_sha in EXPECTED_ARCHIVES:
            with self.subTest(profile=profile):
                sdk = PACKAGES / profile
                archive = sdk / "lib/libTiRTC.a"
                data = archive.read_bytes()
                self.assertEqual(
                    hashlib.sha256(data).hexdigest(),
                    expected_sha,
                    f"P4 SDK candidate mismatch in {profile}",
                )
                attributes = subprocess.check_output(
                    ["readelf", "-A", str(archive)], text=True
                )
                architectures = re.findall(r'Tag_RISCV_arch: "([^"]+)"', attributes)
                self.assertTrue(
                    architectures
                    and all(
                        bool(re.search(r"_(?:b|zba|zbb|zbs)\d", arch)) == needs_b
                        for arch in architectures
                    ),
                    f"wrong instruction set in {profile}",
                )
                self.assertIn(
                    "LIBC=newlib",
                    (sdk / "manifest/build-contract.env").read_text(encoding="utf-8"),
                )
                self.assertIn(b"v2.6.3\x00", data)
                self.assertIn(b'"tirtc":"v2.6.3-', data)
                with tempfile.TemporaryDirectory(prefix="p4-sdk-link-") as directory:
                    member = Path(directory) / "member.o"
                    with member.open("wb") as output:
                        subprocess.run(
                            ["ar", "p", str(archive), "crc32.o"],
                            stdout=output,
                            check=True,
                        )
                    self.assertIn(
                        "RISC-V",
                        subprocess.check_output(["readelf", "-h", str(member)], text=True),
                    )

    def test_43c_p4_revision_min_and_tirtc_package_contract(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board_path = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product_path = ROOT / "products/companion/product.json"
        board = json.loads(board_path.read_text(encoding="utf-8"))
        self.assertEqual(board["wiring"]["p4"]["revision_min"], 100)
        self.assertEqual(board["wiring"]["p4"]["cpu_mhz"], 360)
        files = gen.render(ROOT, board_path, product_path)
        p4_defaults = files["xiaotai_p4.defaults"].decode("ascii")
        self.assertIn("CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y\n", p4_defaults)
        self.assertIn("CONFIG_ESP32P4_REV_MIN_100=y\n", p4_defaults)
        self.assertIn("CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360=y\n", p4_defaults)
        self.assertTrue(
            (PACKAGES / "rev-lt3-idf6.1.1/SHA256SUMS.txt").is_file()
        )

    def test_p4_esp_video_2_6_and_esp_ipa_2_5_native_rev_lt3_contract(self):
        profile = _resolve_p4_profile_dir(ROOT, {"target": "esp32p4", "project_dir": "firmware/esp-idf/app"})
        self.assertIsNotNone(profile, "esp32p4 chip profile not found")
        manifest = (profile / "main/idf_component.yml").read_text(encoding="utf-8")
        self.assertRegex(
            manifest,
            r'espressif/esp_video:\s*\n\s+version:\s*"==2\.6\.0"',
        )
        self.assertRegex(
            manifest,
            r'espressif/esp_h264:\s*\n\s+version:\s*"==1\.4\.1"',
        )
        self.assertRegex(
            manifest,
            r'espressif/esp_hosted:\s*\n\s+version:\s*"==3\.0\.7"',
        )

        lock_text = (profile / "dependencies.lock").read_text(encoding="utf-8")
        self.assertNotRegex(lock_text, r"path:\s*/(?:Users|home)/")
        locked_versions = _parse_lock_versions(lock_text)

        self.assertEqual(locked_versions.get("espressif/esp_video"), "2.6.0")
        self.assertEqual(locked_versions.get("espressif/esp_ipa"), "2.5.0")
        self.assertEqual(locked_versions.get("espressif/esp_h264"), "1.4.1")
        self.assertEqual(locked_versions.get("espressif/esp_hosted"), "3.0.7")

        app_cmake = (ROOT / "firmware/esp-idf/app/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertNotIn("IMPORTED_LOCATION", app_cmake)

    def test_all_p4_rev_lt3_camera_boards_enforce_min_esp_video_and_esp_ipa(self):
        checked, errors = _check_p4_rev_lt3_camera_components(ROOT)
        self.assertIn("waveshare-esp32p4-touch-lcd-43c-v10", checked)
        self.assertEqual(errors, [])

    def test_p4_rev_lt3_camera_component_guard_rejects_downgraded_versions(self):
        def write_case(
            root: Path,
            *,
            board_id: str,
            rev_min: int,
            camera_presence: str,
            profile_rel: str,
            esp_video_ver: str,
            esp_ipa_ver: str | None,
        ) -> None:
            board_file = root / f"boards/vendor/{board_id}/board.json"
            board_file.parent.mkdir(parents=True, exist_ok=True)
            board_file.write_text(
                json.dumps({
                    "id": board_id,
                    "target": "esp32p4",
                    "project_dir": "firmware/esp-idf/app",
                    "peripherals": {"camera": {"presence": camera_presence}},
                    "wiring": {"p4": {"revision_min": rev_min}},
                }),
                encoding="utf-8",
            )
            profile_dir = root / "firmware/esp-idf" / profile_rel
            (profile_dir / "main").mkdir(parents=True, exist_ok=True)
            (profile_dir / "main/idf_component.yml").write_text(
                f'dependencies:\n  espressif/esp_video:\n    version: "=={esp_video_ver}"\n',
                encoding="utf-8",
            )
            if esp_ipa_ver is not None:
                (profile_dir / "dependencies.lock").write_text(
                    "dependencies:\n"
                    "  espressif/esp_video:\n"
                    f"    version: {esp_video_ver}\n"
                    "  espressif/esp_ipa:\n"
                    f"    version: {esp_ipa_ver}\n",
                    encoding="utf-8",
                )

        # 1. Negative: legacy profile path with esp_video == 2.5.0 must fail.
        with tempfile.TemporaryDirectory(prefix="p4-guard-video-") as tmp:
            root = Path(tmp)
            write_case(
                root,
                board_id="p4-rev1-cam",
                rev_min=100,
                camera_presence="required",
                profile_rel="esp32p4/waveshare-p4-xiaotai",
                esp_video_ver="2.5.0",
                esp_ipa_ver="2.5.0",
            )
            checked, errors = _check_p4_rev_lt3_camera_components(root)
            self.assertEqual(checked, ["p4-rev1-cam"])
            self.assertTrue(any("espressif/esp_video" in err for err in errors), errors)

        # 2. Negative: post-migration common/chips/esp32p4 path with esp_ipa == 2.4.0 must fail.
        with tempfile.TemporaryDirectory(prefix="p4-guard-ipa-") as tmp:
            root = Path(tmp)
            write_case(
                root,
                board_id="p4-rev1-cam-common",
                rev_min=100,
                camera_presence="optional",
                profile_rel="common/chips/esp32p4",
                esp_video_ver="2.6.0",
                esp_ipa_ver="2.4.0",
            )
            checked, errors = _check_p4_rev_lt3_camera_components(root)
            self.assertEqual(checked, ["p4-rev1-cam-common"])
            self.assertTrue(any("espressif/esp_ipa" in err for err in errors), errors)

        # 3. Boundary: rev_min >= 300 or camera absent should not trigger false positives.
        with tempfile.TemporaryDirectory(prefix="p4-guard-skip-") as tmp:
            root = Path(tmp)
            write_case(
                root,
                board_id="p4-rev3-cam",
                rev_min=300,
                camera_presence="required",
                profile_rel="common/chips/esp32p4",
                esp_video_ver="2.5.0",
                esp_ipa_ver="2.4.0",
            )
            write_case(
                root,
                board_id="p4-rev1-nocam",
                rev_min=100,
                camera_presence="absent",
                profile_rel="common/chips/esp32p4",
                esp_video_ver="2.5.0",
                esp_ipa_ver="2.4.0",
            )
            checked, errors = _check_p4_rev_lt3_camera_components(root)
            self.assertEqual(checked, [])
            self.assertEqual(errors, [])


if __name__ == "__main__":
    unittest.main()
