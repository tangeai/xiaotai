#!/usr/bin/env python3
"""Board manifest discovery, validation, and platform build dispatch."""

from __future__ import annotations

import json
import re
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Iterable

from . import board_wiring

GENERIC_APP = "firmware/esp-idf/app"
BEKEN_APP = "firmware/beken/app"
COMPANION = "products/companion/product.json"

# Original board ID -> (schema, manifest, project). An entry only grants
# access while the project remains on the migration allowlist.
LEGACY_BOARDS = {
    "lckfb-esp32s3": (1, "boards/lckfb/esp32s3/board.json",
                     "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai"),
}
LEGACY_PROJECTS = {path: project for version, path, project in LEGACY_BOARDS.values() if version == 2}
# C3: 400 KiB SRAM less 16 KiB cache; IDF main D/IRAM is [0x3FC80000, 0x3FCE0000).
RAM_LIMITS = {"esp32c3": 384 * 1024, "esp32c6": 512 * 1024}


ID_PATTERN = re.compile(r"^[a-z0-9]+(?:-[a-z0-9]+)*$")
PROFILE_MODEL_PATTERN = re.compile(r"[!-~](?:[ -~]*[!-~])?")
OPENKIT_APP = "firmware/openkit/app"
LINUX_APP = "firmware/linux/app"
PLATFORM_TARGETS = {
    "openkit": {"ec718pm", "ec718hm"},
    "linux": {"rv1106"},
    "esp-idf": {"esp32c3", "esp32c6", "esp32s3", "esp32p4", "esp32s31"},
    "beken": {"bk7258", "bk7259"},
}
MIGRATION_STAGES = {"legacy-project", "platform-project", "board-adapter"}
# Deployed storage a board may declare (boards/schema/README.md): every field is required.
STORAGE_SPACE = r"[A-Za-z0-9_]{1,15}"
LEGACY_STORAGE = {
    "identity": {"layout": "record", "space": STORAGE_SPACE, "fingerprint": "(?:upper|lower)-colon",
                 "client_prefix": r"[a-z0-9][a-z0-9-]{0,50}"},
    "wifi": {"layout": "plain", "space": STORAGE_SPACE},
}
SCHEMA_VERSIONS = (1, 2)
TIERS = ("T1", "T2", "T3")
# "bring-up": registered for builds and products, never part of a release
# (download pages, release assets, version sources). Omitted means released.
STATUSES = ("released", "bring-up")
# Schema 2: each hardware capability must be backed by a declared peripheral.
CAPABILITY_PERIPHERALS = {
    "audio": ("microphone", "speaker"),
    "buttons": ("buttons",),
    "camera-h264": ("camera",),
    "camera-mjpeg": ("camera",),
    "display": ("display",),
    "touch": ("touch",),
}


class ManifestError(ValueError):
    def __init__(self, message, path=""):
        super().__init__(message)
        self.path = path


@dataclass(frozen=True)
class Board:
    manifest_path: Path
    data: dict[str, Any]

    @property
    def id(self) -> str:
        return self.data["id"]

    @property
    def released(self) -> bool:
        return self.data.get("status", "released") == "released"

    @property
    def project_dir(self) -> str:
        return self.data["project_dir"]

    def default_variant(self) -> str:
        defaults = [item["name"] for item in self.data["variants"] if item["default"]]
        if len(defaults) != 1:
            raise ManifestError(f"{self.id}: exactly one variant must be default")
        return defaults[0]

    def has_variant(self, name: str) -> bool:
        return any(item["name"] == name for item in self.data["variants"])

    def project_path(self, root: Path) -> Path:
        """Return the validated project directory for this board."""
        return _resolve_inside(root, self.project_dir, "project_dir")


def _require_type(data: dict[str, Any], name: str, expected: type) -> Any:
    value = data.get(name)
    if not isinstance(value, expected):
        raise ManifestError(f"{name} must be {expected.__name__}")
    return value


def _resolve_inside(root: Path, relative: str, label: str) -> Path:
    path = Path(relative)
    if path.is_absolute():
        raise ManifestError(f"{label} must be relative to the repository")
    resolved = (root / path).resolve()
    try:
        resolved.relative_to(root.resolve())
    except ValueError as exc:
        raise ManifestError(f"{label} escapes the repository: {relative}") from exc
    return resolved


def load_interaction_profiles(root: Path) -> dict[str, dict[str, Any]]:
    path = root / "product" / "interaction" / "profiles.json"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ManifestError(f"cannot load interaction profiles: {exc}") from exc
    if not isinstance(data, dict) or data.get("schema_version") != 1:
        raise ManifestError("interaction profile registry must use schema_version 1")
    profiles = data.get("profiles")
    if not isinstance(profiles, dict) or not profiles:
        raise ManifestError("interaction profile registry is empty")
    for name, profile in profiles.items():
        if not isinstance(name, str) or not ID_PATTERN.fullmatch(name):
            raise ManifestError(f"invalid interaction profile name: {name}")
        if not isinstance(profile, dict):
            raise ManifestError(f"interaction profile {name} must be an object")
        required = profile.get("required_capabilities")
        if not isinstance(required, list) or not all(isinstance(item, str) for item in required):
            raise ManifestError(f"interaction profile {name} has invalid required_capabilities")
    return profiles


def load_layout_profiles(root: Path) -> dict[str, dict[str, Any]]:
    path = root / "product" / "interaction" / "profiles.json"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ManifestError(f"cannot load layout profiles: {exc}") from exc
    layouts = data.get("layouts") if isinstance(data, dict) else None
    if not isinstance(layouts, dict) or not layouts:
        raise ManifestError("layout profile registry is empty")
    for name, layout in layouts.items():
        if not isinstance(name, str) or not ID_PATTERN.fullmatch(name):
            raise ManifestError(f"invalid layout profile name: {name}")
        if not isinstance(layout, dict):
            raise ManifestError(f"layout profile {name} must be an object")
        required = layout.get("required_capabilities")
        if not isinstance(required, list) or not all(isinstance(item, str) for item in required):
            raise ManifestError(f"layout profile {name} has invalid required_capabilities")
        expected_font = {"none": 0, "compact": 18, "large": 26}.get(name)
        font_size = layout.get("font_size_px")
        if type(font_size) is not int or font_size != expected_font:
            raise ManifestError(f"layout profile {name} requires font_size_px={expected_font}")
    return layouts


PERIPHERAL_FIELDS = {
    "display": {"kind", "width", "height", "color_bits", "count", "full_ui_capable", "part"},
    "touch": {"part"},
    "camera": {"width", "height", "codec", "part"},
    "microphone": {"sample_rate_hz", "channels", "part"},
    "speaker": {"sample_rate_hz", "channels", "part"},
    "buttons": {"count", "part"},
}


def validate_display(device: dict[str, Any]) -> None:
    count = device.get("count", 1)
    if type(count) is not int or not 1 <= count <= 65536:
        raise ManifestError("peripherals.display.count must be an integer in 1..65536",
                            "/peripherals/display/count")
    if "full_ui_capable" in device and type(device["full_ui_capable"]) is not bool:
        raise ManifestError("peripherals.display.full_ui_capable must be boolean",
                            "/peripherals/display/full_ui_capable")


def _validate_peripherals(spec: Any, capabilities: set[str], layout: str | None) -> None:
    if not isinstance(spec, dict) or not set(spec) <= PERIPHERAL_FIELDS.keys():
        raise ManifestError("peripherals requires known peripheral names")
    for name, device in spec.items():
        if not isinstance(device, dict) or not set(device) <= PERIPHERAL_FIELDS[name] | {"presence"}:
            raise ManifestError(f"peripherals.{name} contains invalid fields")
        presence = device.get("presence")
        if presence not in ("required", "optional", "absent"):
            raise ManifestError(f"peripherals.{name} requires required, optional, or absent presence")
        if presence == "absent" and len(device) != 1:
            raise ManifestError(f"peripherals.{name}: absent devices cannot have specifications",
                                f"/peripherals/{name}/presence")
        if ("width" in device) != ("height" in device):
            raise ManifestError(f"peripherals.{name} requires both width and height",
                                f"/peripherals/{name}/" + ("height" if "width" in device else "width"))
        if name == "display":
            validate_display(device)
        for key in {"width", "height", "color_bits", "count", "sample_rate_hz", "channels"} & device.keys():
            if type(device[key]) is not int or device[key] <= 0:
                raise ManifestError(f"peripherals.{name}.{key} must be a positive integer")
        if "part" in device and (not isinstance(device["part"], str) or not device["part"].strip()):
            raise ManifestError(f"peripherals.{name}.part must be a non-empty string")
        if name == "display" and presence != "absent":
            if device.get("kind") not in ("color-lcd", "text-oled"):
                raise ManifestError("peripherals.display requires color-lcd or text-oled kind", "/peripherals/display/kind")
            if device["kind"] == "color-lcd" and ("display" not in capabilities or layout == "none"):
                raise ManifestError("peripherals.display requires a color display layout", "/peripherals/display/kind")
        if "codec" in device:
            codec = device["codec"]
            if codec not in ("h264", "mjpeg") or f"camera-{codec}" not in capabilities:
                raise ManifestError("peripherals.camera.codec disagrees with board capabilities", "/peripherals/camera/codec")


SYSTEM_KEYS = ("boot", "power", "reset")
USER_KEYS = ("main", "vol_up", "vol_down", "ptt", "call", "aux1", "aux2")


def _validate_keys(data: dict[str, Any], capabilities: set[str]) -> None:
    """The direct registry and generator also run without a JSON Schema validator."""
    keys = data["keys"]
    if not isinstance(keys, list):
        raise ManifestError("/keys expected an array", "/keys")
    required = {"name", "role", "software_readable"}
    names = set()
    has_main = False
    readable = 0
    for index, key in enumerate(keys):
        path = f"/keys/{index}"
        if not isinstance(key, dict) or not required <= key.keys() <= required | {"as"}:
            raise ManifestError(f"{path} requires name, role, software_readable and optional as", path)
        name = key["name"]
        if name not in SYSTEM_KEYS + USER_KEYS or name in names:
            raise ManifestError(f"{path}/name unknown or duplicate key {name!r}", path + "/name")
        names.add(name)
        if key["role"] != ("system" if name in SYSTEM_KEYS else "user"):
            raise ManifestError(f"{path}/role disagrees with {name}", path + "/role")
        value = key["software_readable"]
        if type(value) is not bool or (name == "reset" and value) or (name in USER_KEYS and not value):
            raise ManifestError(f"{path}/software_readable invalid for {name}", path + "/software_readable")
        if "as" in key and (key["as"] != "main" or name not in ("boot", "power") or not value):
            raise ManifestError(f"{path}/as only readable boot or power may supply main", path + "/as")
        if name == "main" or "as" in key:
            if has_main:
                raise ManifestError(f"{path} duplicate source of main", path)
            has_main = True
        readable += value
    if not readable:
        return
    buttons = data["peripherals"].get("buttons", {})
    if "buttons" not in capabilities or buttons.get("presence") not in ("required", "optional"):
        raise ManifestError("readable keys require buttons capability and present peripherals.buttons", "/keys")
    count = buttons.get("count")
    if count is None:
        raise ManifestError("readable keys require peripherals.buttons.count", "/peripherals/buttons/count")
    if readable > count:
        raise ManifestError(f"{readable} readable keys exceed peripherals.buttons.count ({count})", "/keys")
    wired = board_wiring.button_capacity(data)
    if wired is not None and readable > wired:
        raise ManifestError(f"{readable} readable keys exceed wired buttons ({wired})", "/keys")


def _variant_board(data: dict[str, Any], item: dict[str, Any], index: int) -> dict[str, Any]:
    """A variant replaces whole peripheral descriptors, leaving other devices intact."""
    overrides = item.get("peripherals", {})
    _validate_peripherals(overrides, set(data["capabilities"]), None)
    absent = {name for name, spec in overrides.items() if spec["presence"] == "absent"}
    caps = [cap for cap in data["capabilities"] if absent.isdisjoint(CAPABILITY_PERIPHERALS.get(cap, ()))]
    board = {**data, "capabilities": caps, "peripherals": {**data["peripherals"], **overrides},
             "variants": [{"name": item["name"], "default": True}]}
    try:
        if "buttons" in overrides and "keys" in board:
            _validate_keys(board, set(caps))
        _validate_capabilities(overrides, set(caps), partial=True)
    except ManifestError as exc:
        pointer = "/peripherals/buttons" if exc.path == "/keys" else exc.path
        raise ManifestError(f"variant {item['name']}: {exc}", f"/variants/{index}{pointer}") from None
    return board


def select_variant(data: dict[str, Any], variant: str | None = None) -> dict[str, Any]:
    """Resolve one validated board before checking the product or generating config."""
    variants = data.get("variants", [])
    if not variants and variant is None:
        return data
    for index, item in enumerate(variants):
        selected = item["default"] if variant is None else item["name"] == variant
        if selected:
            if len(variants) == 1 and "peripherals" not in item:
                return data
            return _variant_board(data, item, index)
    raise ManifestError(f"unknown variant {variant!r}", "/variants")


def _validate_project(root: Path, path: Path, data: dict[str, Any]) -> None:
    """Bind native projects to their owners even when validating a single manifest."""
    project = data["project_dir"]
    expected = f"firmware/{data['platform']}/app"
    if data["schema_version"] == 2 and project == expected:
        return
    manifest = path.resolve()
    registered = manifest.is_relative_to((root / "boards").resolve())
    owner = LEGACY_BOARDS.get(data["id"])
    # External drafts have no repository layout. A copy claiming a known ID
    # and a native project must still match the ID's registered project.
    if not registered and (owner is None or not project.startswith("firmware/")):
        return
    if not (root / "firmware").is_dir() and not project.startswith("firmware/"):
        return
    if (owner and owner[0] == data["schema_version"] and owner[2] == project
            and (not registered or manifest == root.resolve() / owner[1])
            and Path(project).parts[1:3] == (data["platform"], data["target"])):
        allowlist = root / "tools/firmware_layout_allowlist.txt"
        if allowlist.is_file() and any(line.partition("#")[0].strip() == project
                                       for line in allowlist.read_text(encoding="utf-8").splitlines()):
            return
    if data["schema_version"] == 1:
        raise ManifestError(f"project_dir {project} is not an allowlisted project for {data['id']}", "/project_dir")
    raise ManifestError(f"project_dir must use the shared project {expected}", "/project_dir")


def _validate_memory(data: dict[str, Any]) -> None:
    """A draft has no product yet. Even the smallest shared build must fit."""
    limit = RAM_LIMITS.get(data["target"])
    if limit is None:
        return
    resources = data.get("resources", {})
    ram = resources.get("ram_bytes")
    if type(ram) is not int or not 0 < ram <= limit:
        raise ManifestError(f"resources.ram_bytes must declare internal RAM in 1..{limit}", "/resources/ram_bytes")

    from . import product_build

    reserved = resources.get("reserved_bytes", {}).get("ram_bytes", 0)
    minimum = reserved + sum(product_build.ALLOWANCES[name][1] * 1024 for name in ("runtime", "wifi"))
    if minimum > ram:
        raise ManifestError(f"OVER_BUDGET: shared runtime and reservations need {minimum} bytes, capacity {ram}",
                            "/resources/ram_bytes")


def _validate_schema2_hardware(data: dict[str, Any], capabilities: set[str]) -> None:
    """Common gate for strict single-file validation, registry and generation."""
    _validate_memory(data)
    tier = data["tier"]
    if not isinstance(tier, str) or tier not in TIERS:
        raise ManifestError("tier must be T1, T2, or T3")
    if tier == "T3" and "camera-h264" not in capabilities:
        raise ManifestError("tier T3 requires the camera-h264 capability", "/tier")
    peripherals = data["peripherals"]
    _validate_peripherals(peripherals, capabilities, None)
    if "keys" in data:
        _validate_keys(data, capabilities)
    # Top-level keys are common to all variants. Check even the non-default
    # variants here so strict single-file validation and generation agree.
    variants = _require_type(data, "variants", list)
    for index, item in enumerate(variants):
        if not isinstance(item, dict) or not {"name", "default"} <= item.keys():
            raise ManifestError("each variant requires default, name", f"/variants/{index}")
        if "peripherals" in item:
            _variant_board(data, item, index)
    _validate_capabilities(peripherals, capabilities)
    try:
        board_wiring.validate_routes(data)
    except board_wiring.WiringError as exc:
        raise ManifestError(str(exc), exc.path) from None


def _validate_capabilities(peripherals, capabilities, *, partial=False):
    present = {name for name, device in peripherals.items() if device["presence"] != "absent"}
    for capability, names in CAPABILITY_PERIPHERALS.items():
        missing = [name for name in names if name not in present]
        if not partial and capability in capabilities and missing:
            raise ManifestError(
                f"capability {capability} requires peripherals: {', '.join(missing)}", f"/peripherals/{missing[0]}"
            )
    declared = {name for names in CAPABILITY_PERIPHERALS.values() for name in names}
    for name in sorted(present & declared):
        backing = [cap for cap, names in CAPABILITY_PERIPHERALS.items() if name in names]
        if not capabilities & set(backing):
            raise ManifestError(f"peripherals.{name} is declared without a matching capability", f"/peripherals/{name}/presence")


def _validate_linux_facts(data: dict[str, Any]) -> None:
    """Accept only facts represented by the integrated table and local builder."""
    if data["schema_version"] != 2:
        raise ManifestError("embedded Linux requires schema 2", "/schema_version")
    if data["project_dir"] != LINUX_APP:
        raise ManifestError(f"embedded Linux requires {LINUX_APP}", "/project_dir")
    if data["target"] not in PLATFORM_TARGETS["linux"]:
        raise ManifestError("unregistered embedded Linux target", "/target")
    # No public artifact layout until the download index supports this platform.
    if data.get("status") != "bring-up":
        raise ManifestError("embedded Linux currently supports only bring-up boards", "/status")
    _require_linux_variant(data)
    sdk = data["sdk"]
    if not isinstance(sdk.get("name"), str) or not sdk["name"].strip():
        raise ManifestError("embedded Linux requires an SDK name", "/sdk/name")
    version = sdk.get("version")
    if (not isinstance(version, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._+-]*", version)
            or version.casefold() in {"head", "main", "master", "latest"} or version == "0" * 40):
        raise ManifestError("specify a fixed SDK version", "/sdk/version")

    resources = data["resources"]
    if set(resources) != {"flash_bytes", "psram_bytes", "ddr_bytes", "emmc_bytes"}:
        raise ManifestError("embedded Linux requires separate DDR and eMMC resource facts", "/resources")
    for key in ("flash_bytes", "psram_bytes"):
        if resources[key] is not None:
            raise ManifestError("do not substitute eMMC/DDR for flash/PSRAM", f"/resources/{key}")
    for key in ("ddr_bytes", "emmc_bytes"):
        value = resources[key]
        if value is not None and (type(value) is not int or value <= 0):
            raise ManifestError(f"resources.{key} must be a positive integer or null", f"/resources/{key}")

    supported = {"audio", "aec", "camera-h264", "camera-mjpeg", "display", "touch",
                 "wifi", "wifi-hosted", "ethernet"}
    for index, capability in enumerate(data["capabilities"]):
        if capability not in supported:
            raise ManifestError(f"no system-managed provider for {capability}", f"/capabilities/{index}")
    if "wiring" in data and not {"wifi", "wifi-hosted"}.intersection(data["capabilities"]):
        raise ManifestError("hosted network route requires Wi-Fi", "/wiring/devices/network")


def validate_board_facts(root: Path, path: Path, data: dict[str, Any]) -> dict[str, Any]:
    """Use the same project identity for ownership, uniqueness, dispatch and generation."""
    try:
        project = _resolve_inside(root, data["project_dir"].replace("\\", "/"), "project_dir")
    except ManifestError as exc:
        raise ManifestError(str(exc), "/project_dir") from None
    data = {**data, "project_dir": project.relative_to(root.resolve()).as_posix()}
    if data["platform"] == "linux":
        _validate_linux_facts(data)
    elif data["project_dir"] == LINUX_APP:
        raise ManifestError("the shared Linux project requires a registered Linux platform", "/platform")
    _validate_project(root, path, data)
    if data["schema_version"] == 2:
        _validate_schema2_hardware(data, set(data["capabilities"]))
    return data


def _validate_legacy_storage(storage: Any) -> None:
    """Storage of firmware shipped before 3.0: a wrong value here hides a device's binding."""
    base = "/migration/legacy_storage"
    if not isinstance(storage, dict) or not storage or not storage.keys() <= LEGACY_STORAGE.keys():
        raise ManifestError("migration.legacy_storage supports only identity and wifi", base)
    for part, entry in storage.items():
        rules = LEGACY_STORAGE[part]
        if not isinstance(entry, dict) or entry.keys() != rules.keys():
            raise ManifestError(f"legacy_storage.{part} requires exactly: {', '.join(rules)}", f"{base}/{part}")
        for field, pattern in rules.items():
            if not isinstance(entry[field], str) or not re.fullmatch(pattern, entry[field]):
                raise ManifestError(f"legacy_storage.{part}.{field} is invalid", f"{base}/{part}/{field}")


def _validate_modem_platform(data: dict[str, Any]) -> None:
    """Only a registered modem port supplies cellular service."""
    platform = data["platform"]
    if (platform == "openkit") != (data["project_dir"] == OPENKIT_APP):
        raise ManifestError(f"{OPENKIT_APP} requires an OpenKit board and vice versa")
    if platform == "openkit":
        from . import openkit
        openkit.validate_board(data)
    elif "cellular" in data["capabilities"]:
        raise ManifestError("cellular requires a registered modem platform")


def _validate_project_entry(root: Path, data: dict[str, Any]) -> None:
    platform = data["platform"]
    project_dir = root / data["project_dir"]
    if not project_dir.is_dir():
        raise ManifestError(f"project_dir does not exist: {data['project_dir']}")
    entry = "openkit.mk" if platform == "openkit" else "CMakeLists.txt"
    if not (project_dir / entry).is_file():
        raise ManifestError(f"project_dir is missing {entry}")
    if platform == "beken" and not (project_dir / "tools" / "build.sh").is_file():
        raise ManifestError("Beken project is missing tools/build.sh")


def validate_manifest(
    root: Path,
    path: Path,
    data: dict[str, Any],
    interaction_profiles: dict[str, dict[str, Any]],
    layout_profiles: dict[str, dict[str, Any]],
    *,
    check_project: bool = True,
) -> Board:
    required = {
        "schema_version", "id", "vendor", "model", "revision", "platform",
        "target", "sdk", "project_dir", "capabilities", "resources", "variants",
        "migration",
    }
    optional = {"evidence", "status"}
    version = data.get("schema_version")
    if type(version) is not int or version not in SCHEMA_VERSIONS:
        raise ManifestError("schema_version must be 1 or 2")
    managed = version == 2 and data.get("platform") == "beken"
    if version == 2:
        required |= {"tier", "peripherals"}
        optional |= {"keys", "coprocessors", "profile_model"}
        if managed:
            required.add("sdk_managed")
        else:
            optional.add("wiring")
    missing = sorted(required - data.keys())
    unknown = sorted(data.keys() - required - optional)
    if missing:
        raise ManifestError(f"missing fields: {', '.join(missing)}")
    if unknown:
        raise ManifestError(f"unknown fields: {', '.join(unknown)}")

    board_id = _require_type(data, "id", str)
    if not ID_PATTERN.fullmatch(board_id):
        raise ManifestError("id must be lowercase kebab-case")
    for field in ("vendor", "model", "project_dir"):
        if not _require_type(data, field, str).strip():
            raise ManifestError(f"{field} must not be empty")
    if data["revision"] is not None and not isinstance(data["revision"], str):
        raise ManifestError("revision must be a string or null")
    if "profile_model" in data and not PROFILE_MODEL_PATTERN.fullmatch(_require_type(data, "profile_model", str)):
        raise ManifestError("profile_model must be printable ASCII without outer spaces", "/profile_model")

    platform = _require_type(data, "platform", str)
    target = _require_type(data, "target", str)
    sdk = _require_type(data, "sdk", dict)
    if set(sdk) != {"name", "version"} or not all(
        isinstance(sdk[key], str) and sdk[key].strip() for key in ("name", "version")
    ):
        raise ManifestError("sdk requires non-empty name and version")

    capabilities = _require_type(data, "capabilities", list)
    if not all(
        isinstance(item, str) and ID_PATTERN.fullmatch(item) for item in capabilities
    ) or len(capabilities) != len(set(capabilities)):
        raise ManifestError("capabilities must be unique lowercase kebab-case strings")

    resources = _require_type(data, "resources", dict)
    if platform != "linux":
        base = {"flash_bytes", "psram_bytes"}
        optional = {"ram_bytes", "reserved_bytes", "octal_memory"} if version == 2 else set()
        if not base <= resources.keys() <= base | optional:
            raise ManifestError("resources requires flash_bytes and psram_bytes")
        if type(resources.get("octal_memory", False)) is not bool:
            raise ManifestError("resources.octal_memory must be boolean")
        for key in base | ({"ram_bytes"} & resources.keys()):
            value = resources[key]
            if value is None and key in base:
                continue
            minimum = 0 if key == "psram_bytes" and version == 2 else 1
            if type(value) is not int or value < minimum:
                raise ManifestError(f"resources.{key} must be an integer >= {minimum}")
        if version == 2:
            reserved = resources.get("reserved_bytes", {})
            if not isinstance(reserved, dict) or ("reserved_bytes" in resources and not reserved):
                raise ManifestError("invalid resources.reserved_bytes")
            for key, amount in reserved.items():
                if key not in base | {"ram_bytes"} or type(amount) is not int or not 0 <= amount <= (resources.get(key) or 0):
                    raise ManifestError(f"invalid resources.reserved_bytes.{key}")
    data = validate_board_facts(root, path, data)

    if platform not in PLATFORM_TARGETS:
        raise ManifestError(f"unsupported platform: {platform}")
    if target not in PLATFORM_TARGETS[platform]:
        raise ManifestError(f"target {target} does not belong to platform {platform}")
    _validate_modem_platform(data)
    if managed != (data["project_dir"] == BEKEN_APP):
        raise ManifestError(f"{BEKEN_APP} requires a schema 2 Beken board and vice versa")
    if target == "esp32c6" and (version != 2 or "wiring" not in data):
        raise ManifestError("esp32c6 requires schema 2 wiring", "/wiring")
    if version == 2 and (managed or "wiring" in data):
        try:
            board_wiring.validate_drivers(data)
        except board_wiring.WiringError as exc:
            raise ManifestError(str(exc), exc.path) from None
        if data.get("wiring", {}).get("hooks") and not path.with_name("board_hooks.c").is_file():
            raise ManifestError("wiring.hooks requires board_hooks.c")

    variants = _require_type(data, "variants", list)
    if not variants:
        raise ManifestError("variants must not be empty")
    variant_names: list[str] = []
    default_count = 0
    product_choices = {"interaction_profile", "layout_profile"}
    variant_required = {"name", "default"} | (product_choices if version == 1 else set())
    for variant in variants:
        if version == 2 and isinstance(variant, dict) and product_choices & variant.keys():
            raise ManifestError(
                "schema 2 variants keep hardware differences only; "
                "interaction_profile and layout_profile belong in product.json"
            )
        if (not isinstance(variant, dict) or not variant_required <= variant.keys() or
                not variant.keys() <= variant_required | {"peripherals"}):
            raise ManifestError(
                "each variant requires " + ", ".join(sorted(variant_required))
            )
        name = variant["name"]
        if not isinstance(name, str) or not ID_PATTERN.fullmatch(name):
            raise ManifestError("variant name must be lowercase kebab-case")
        if not isinstance(variant["default"], bool):
            raise ManifestError("variant default must be boolean")
        if version == 2:
            variant_names.append(name)
            default_count += int(variant["default"])
            continue
        interaction_profile = variant["interaction_profile"]
        if interaction_profile not in interaction_profiles:
            raise ManifestError(f"unknown interaction profile: {interaction_profile}")
        required_capabilities = set(
            interaction_profiles[interaction_profile]["required_capabilities"]
        )
        missing_capabilities = sorted(required_capabilities - set(capabilities))
        if missing_capabilities:
            raise ManifestError(
                f"interaction profile {interaction_profile} requires capabilities: "
                f"{', '.join(missing_capabilities)}"
            )
        layout_profile = variant["layout_profile"]
        if layout_profile not in layout_profiles:
            raise ManifestError(f"unknown layout profile: {layout_profile}")
        layout_capabilities = set(layout_profiles[layout_profile]["required_capabilities"])
        missing_layout_capabilities = sorted(layout_capabilities - set(capabilities))
        if missing_layout_capabilities:
            raise ManifestError(
                f"layout profile {layout_profile} requires capabilities: "
                f"{', '.join(missing_layout_capabilities)}"
            )
        if interaction_profile == "headless-key" and layout_profile != "none":
            raise ManifestError("headless-key interaction requires the none layout")
        if interaction_profile != "headless-key" and layout_profile == "none":
            raise ManifestError(f"{interaction_profile} interaction requires a display layout")
        if "peripherals" in variant:
            _validate_peripherals(variant["peripherals"], set(capabilities), layout_profile)
        variant_names.append(name)
        default_count += int(variant["default"])
    if (managed or "wiring" in data) and variants != [{"name": "default", "default": True}]:
        raise ManifestError("wiring requires a single default variant")
    if len(variant_names) != len(set(variant_names)):
        raise ManifestError("variant names must be unique")
    if default_count != 1:
        raise ManifestError("exactly one variant must be default")

    migration = _require_type(data, "migration", dict)
    if not migration.keys() <= {"stage", "legacy_storage"}:
        raise ManifestError("migration supports only stage and legacy_storage", "/migration")
    if migration.get("stage") not in MIGRATION_STAGES:
        raise ManifestError("migration.stage is invalid")
    if "legacy_storage" in migration:
        if version != 2 or platform != "esp-idf":
            raise ManifestError("migration.legacy_storage requires a schema 2 ESP-IDF board", "/migration/legacy_storage")
        _validate_legacy_storage(migration["legacy_storage"])

    if check_project:
        _validate_project_entry(root, data)
    if data["project_dir"] == GENERIC_APP:
        if "wiring" not in data:
            raise ManifestError("generic app requires wiring")
    elif not managed and not (path.parent / "README.md").is_file():
        raise ManifestError("board directory is missing README.md")

    if data.get("status", "released") not in STATUSES:
        raise ManifestError("status must be released or bring-up")
    evidence = data.get("evidence", {})
    if not isinstance(evidence, dict) or not set(evidence).issubset({"hardware_ir", "probe_report"}):
        raise ManifestError("evidence supports only hardware_ir and probe_report")
    for label, relative in evidence.items():
        if not isinstance(relative, str) or not _resolve_inside(root, relative, f"evidence.{label}").is_file():
            raise ManifestError(f"evidence.{label} does not exist: {relative}")

    return Board(path, data)


def load_boards(root: Path) -> list[Board]:
    boards: list[Board] = []
    errors: list[str] = []
    interaction_profiles = load_interaction_profiles(root)
    layout_profiles = load_layout_profiles(root)
    for path in sorted((root / "boards").glob("*/*/board.json")):
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
            if not isinstance(data, dict):
                raise ManifestError("manifest root must be an object")
            boards.append(
                validate_manifest(root, path, data, interaction_profiles, layout_profiles)
            )
        except (OSError, json.JSONDecodeError, ManifestError) as exc:
            errors.append(f"{path.relative_to(root)}: {exc}")
    if not boards and not errors:
        errors.append("no board manifests found under boards/<vendor>/<board>/board.json")

    seen: dict[str, Path] = {}
    projects: dict[str, Path] = {}
    for board in boards:
        if board.id in seen:
            errors.append(
                f"duplicate board id {board.id}: {seen[board.id].relative_to(root)} and "
                f"{board.manifest_path.relative_to(root)}"
            )
        seen[board.id] = board.manifest_path
        if board.project_dir not in (GENERIC_APP, BEKEN_APP, LINUX_APP, OPENKIT_APP) and board.project_dir in projects:
            errors.append(
                f"project_dir {board.project_dir} is registered by multiple boards; "
                "use a platform-project manifest only after it selects one board adapter"
            )
        projects[board.project_dir] = board.manifest_path
    if errors:
        raise ManifestError("\n".join(errors))
    return boards


def find_board(boards: Iterable[Board], board_id: str) -> Board:
    matches = [board for board in boards if board.id == board_id]
    if not matches:
        raise ManifestError(f"unknown board id: {board_id}")
    return matches[0]


def _require_linux_variant(data: dict[str, Any]) -> None:
    # The integrated builder consumes top-level peripherals. Never silently
    # ignore an alternate hardware description or an override in a variant.
    variants = data["variants"]
    if variants != [{"name": "default", "default": True}] or variants[0]["default"] is not True:
        raise ManifestError("embedded Linux currently supports only the default hardware variant", "/variants")


def beken_build_dir(root: Path, board: Board, variant: str, product: Path = Path(COMPANION)) -> Path:
    product_id = product.parent.name
    if product.name != "product.json" or not ID_PATTERN.fullmatch(product_id):
        raise ManifestError("--product must select <product-id>/product.json")
    return board.project_path(root) / "build" / board.id / product_id / variant


def build_command(
    root: Path,
    board: Board,
    variant: str,
    product: Path | None = None,
    *,
    out: Path | None = None,
    factory_updater: Path | None = None,
    tirtc_dir: Path | str | None = None,
    release: bool = False,
) -> tuple[list[str], Path]:
    if board.project_dir == OPENKIT_APP:
        from . import openkit
        if not board.has_variant(variant):
            raise ManifestError(f"{board.id}: unknown variant {variant}")
        if release or factory_updater is not None:
            raise ManifestError("OpenKit bring-up builds do not support --release or --factory-updater")
        return openkit.command(root, board, product, out, tirtc_dir), root
    if product is not None and board.project_dir == LINUX_APP:
        raise ManifestError("embedded Linux currently supports only the default product (omit --product)")
    if product is not None and board.project_dir not in (BEKEN_APP, GENERIC_APP):
        raise ManifestError("--product requires a schema 2 shared-app board")
    if (out is not None or factory_updater is not None) and board.project_dir != GENERIC_APP:
        raise ManifestError("--out and --factory-updater require a schema 2 ESP-IDF shared-app board")
    if tirtc_dir is not None and str(tirtc_dir) != "" and (
        board.data["platform"] != "esp-idf" or board.data["schema_version"] != 2
    ):
        raise ManifestError("--tirtc-dir requires a schema 2 ESP-IDF board")
    if not board.has_variant(variant):
        raise ManifestError(f"{board.id}: unknown variant {variant}")
    project_dir = board.project_path(root)
    if board.data["platform"] == "linux":
        _require_linux_variant(board.data)
        if release or not (root / "tools/build_linux.py").is_file():
            raise ManifestError("embedded Linux requires the local application builder and a non-release build")
        return [sys.executable, "tools/build_linux.py", "--board", str(board.manifest_path.resolve()),
                "--product", COMPANION], root
    if board.project_dir == GENERIC_APP:
        selected_product = product or Path(COMPANION)
        command = [
            sys.executable,
            "tools/build_3_0.py",
            "--board",
            str(board.manifest_path.resolve()),
            "--product",
            selected_product.as_posix(),
        ]
        if out is not None:
            command.extend(["--out", str(out.resolve())])
        if factory_updater is not None:
            command.extend(["--factory-updater", str(factory_updater.resolve())])
        if tirtc_dir is not None:
            tirtc_arg = "" if str(tirtc_dir) == "" else str(Path(tirtc_dir).resolve())
            command.extend(["--tirtc-dir", tirtc_arg])
        if release:
            command.append("--release")
        return command, root
    if board.data["platform"] == "esp-idf":
        command = ["idf.py"]
        if len(board.data["variants"]) > 1 or variant != "default":
            # Forward named singleton variants to override stale native caches.
            command.append(f"-DXIAOTAI_BOARD_VARIANT={variant}")
        if tirtc_dir is not None:
            tirtc_arg = "" if str(tirtc_dir) == "" else Path(tirtc_dir).resolve().as_posix()
            command.append(f"-DXIAOTAI_TIRTC_DIR={tirtc_arg}")
        command.append("build")
        return command, project_dir
    if board.data["platform"] == "beken":
        if board.data["schema_version"] == 2:
            product = product or Path(COMPANION)
            work = beken_build_dir(root, board, variant, product)
            return ["bash", "tools/build.sh", "--board", str(board.manifest_path.resolve()),
                    "--product", str((root / product).resolve()), "--variant", variant,
                    "--out", str(work / "out"), "--generated-dir", str(work / "generated")], project_dir
        return ["bash", "tools/build.sh", *([variant] if len(board.data["variants"]) > 1 else [])], project_dir
    raise ManifestError(f"unsupported platform: {board.data['platform']}")
