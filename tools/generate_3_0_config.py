#!/usr/bin/env python3
"""小钛 3.0 清单驱动生成器：读一份 board.json 和一份 product.json，先按板卡登记规则和产品
P1–P7 规则查兼容，再生成构建输入：

  xiaotai_product_config.h  纯 C11 头文件：产品、板、级别、需求位、首页、语音、响铃超时
  xiaotai_3_0.cmake         CMake 片段：同样的值，加上要编进来的 3.0 组件列表和板目录
  xiaotai_board_gen.c       wiring、sdk_managed 或系统集成板的 C11 板表与驱动工厂接线
  xiaotai_sdk_managed.h     BK7258 共享工程的 SDK 外设配置

固件版本只有一个来源：仓库根的 VERSION（x.y.z、x.y.z-rc.N 或 x.y.z-dev）。头文件和 CMake 片段都带上它和
由它定的构建号（-dev 为 0，-rc.N 为 N，正式版为 1000，与 core/protocol 的设备档案同一规则）；
ESP-IDF 工程把它设成 PROJECT_VER，主机样例直接用头文件里的宏。

生成结果只取决于两份清单和 port/include/xiaotai/needs.h，换行一律 LF、不写时间和本机路径，
所以 Windows 和 Linux 上生成的字节相同。生成文件提交进仓库；--check 只比对不写，用来拦手改
和清单改了忘记重新生成。两种模式都核对固件工程的 main 组件：它要的 3.0 组件必须都在生成的
组件表里（可选的 TiRTC 后端除外），板子给不起的层 main 不能去要。

  python tools/generate_3_0_config.py --board B [--variant NAME] --product P --out DIR [--check]
  python tools/generate_3_0_config.py --all [--check]    # 仓库里登记的全部目标

只用 Python 标准库，Windows PowerShell 和 Linux/WSL 都能直接跑。"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))

from firmware import board_codegen, board_registry, board_wiring, product_registry, product_build  # noqa: E402

HEADER_NAME = "xiaotai_product_config.h"
CMAKE_NAME = "xiaotai_3_0.cmake"
NEEDS_HEADER = Path("port/include/xiaotai/needs.h")
VERSION_FILE = Path("VERSION")
# core/protocol 的 XIAOTAI_PROTOCOL_VERSION_MAX 是 24（含结尾零）；ESP-IDF 应用描述的版本字段 32。
VERSION_MAX = 23
VERSION_RE = re.compile(r"(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})(-dev|-rc\.([1-9][0-9]{0,2}))?")
BUILD_DEV = 0
BUILD_RELEASE = 1000

# 仓库里由生成器管的目标：(板清单, 产品清单, 生成目录)。
COMPANION = board_registry.COMPANION
LEGACY_TARGETS = (
    *((board, COMPANION, project + "/generated") for board, project in board_registry.LEGACY_PROJECTS.items()),
    ("firmware/win32/xiaotai-win32-sample/manifest/win32-virtual-v3/board.json",
     COMPANION,
     "firmware/win32/xiaotai-win32-sample/generated"),
    ("firmware/linux/xiaotai-linux-sample/manifest/linux-virtual-v3/board.json",
     COMPANION,
     "firmware/linux/xiaotai-linux-sample/generated"),
)

# Preserve the checked-in C/CMake format only for these original manifest pairs.
TARGETS = LEGACY_TARGETS

# 不进 boards/ 登记表的主机虚拟板：只在电脑上跑，不出固件包，2.x 构建与发布工具看不到它。
HOST_TARGETS = {"win32", "linux"}
# 接入期的新芯片板（docs/framework/porting-new-chip.md）：platform 写 "rtos"，target 写芯片名，清单放在
# 自己的工程目录里，同样不进 boards/ 登记表；芯片已属某个登记平台（esp-idf、beken）的不能走这条路。
PORT_PLATFORMS = {"rtos"}
HOST_REQUIRED = {"schema_version", "id", "vendor", "model", "platform", "target",
                 "project_dir", "tier", "capabilities", "peripherals", "variants"}
# 主机虚拟板和接入期新芯片板可写的字段：revision 是设备档案的 hw_rev。
HOST_OPTIONAL = {"status", "revision", "keys"}

# 板上声明为 required 的外设 → 构建要求 hal 必须给出的需求位。
PERIPHERAL_NEEDS = {
    "microphone": ("AUDIO_IN",),
    "speaker": ("AUDIO_OUT",),
    "display": ("DISPLAY",),
    "touch": ("TOUCH",),
    "buttons": ("KEY",),
    "camera": ("CAMERA",),
}
# 产品选择 → 需求位（产品要的必须是板子给得起的，P4 已经查过能力）。
FEATURE_NEEDS = {"audio": ("AUDIO_IN", "AUDIO_OUT"), "camera": ("CAMERA",)}
PROFILE_NEEDS = {"display": ("DISPLAY",), "touch": ("TOUCH",), "buttons": ("KEY",)}

# 3.0 组件按固定顺序列出；满足条件的才编进来。条件读板子的 platform 和 capabilities。
COMPONENTS = (
    ("xiaotai_port", lambda b: True),
    ("xiaotai_framework", lambda b: True),
    ("xiaotai_hal", lambda b: b.device),
    ("xiaotai_hal_drivers", lambda b: b.device and bool({"audio", "display", "touch", "buttons"} & b.caps)),
    ("xiaotai_hal_hosted", lambda b: b.device and "wifi-hosted" in b.caps),
    ("xiaotai_hal_camera", lambda b: b.device and b.camera),
    ("xiaotai_eventlog", lambda b: b.device),
    ("xiaotai_at", lambda b: b.device),
    ("xiaotai_json", lambda b: True),
    ("xiaotai_identity", lambda b: b.device),
    ("xiaotai_discovery", lambda b: b.network),
    ("xiaotai_net", lambda b: b.network),
    ("xiaotai_signaling", lambda b: b.network),
    ("xiaotai_rtc", lambda b: True),
    ("xiaotai_media", lambda b: True),
    ("xiaotai_call", lambda b: True),
    ("xiaotai_ai_chat", lambda b: True),
    ("xiaotai_intercom", lambda b: True),
    ("xiaotai_protocol", lambda b: True),
    ("xiaotai_contacts", lambda b: True),
    ("xiaotai_api", lambda b: True),
    ("xiaotai_cloud", lambda b: True),
    ("xiaotai_desk", lambda b: True),
    ("xiaotai_bridge", lambda b: True),
    ("xiaotai_desk_console", lambda b: True),
    ("xiaotai_status_panel", lambda b: b.device and "display" in b.caps),
    # ESP-IDF 板共用的 L6 应用（firmware/esp-idf/common/xiaotai_esp_app）：带屏、带网的板才有它的整套开机检查。
    ("xiaotai_esp_app", lambda b: b.esp and "display" in b.caps and b.network),
)


# 工程的 main 组件按构建开关另加、不进清单生成表的组件（可选的 TiRTC 后端）。
OPTIONAL_MAIN_COMPONENTS = {"xiaotai_rtc_tirtc"}
MAIN_REGISTER_RE = re.compile(r"idf_component_register\((.*?)\)", re.S)
MAIN_COMPONENT_RE = re.compile(r"\bxiaotai_[a-z0-9_]+\b")
# Chip profiles of the shared ESP-IDF app, relative to firmware/esp-idf; tools/build_3_0.py stages them.
ESP_IDF_PROFILES = {
    "esp32c3": "common/chips/esp32c3",
    "esp32c6": "common/chips/esp32c6",
    "esp32p4": "common/chips/esp32p4",
    "esp32s3": "common/chips/esp32s3",
    "esp32s31": "common/chips/esp32s31",
}
HOSTED_BUS_KCONFIG = {
    "sdio": "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SDIO=y\n",
    "spi": "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SPI=y\n",
    "spi-hd": "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SPI_HD=y\n",
    "uart": "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_UART=y\n",
}
_VERSION_SPEC_RE = re.compile(
    r"^(?:==|~=|>=|\^|~)?\s*([0-9]+)\.([0-9]+)(?:\.[0-9]+)?(?:[~+-][A-Za-z0-9._-]+)?\Z"
)


class ConfigError(ValueError):
    pass


class BudgetError(ConfigError):
    """Keep machine-readable diagnostics for callers as well as CLI text."""
    def __init__(self, errors: list[dict[str, str]]) -> None:
        super().__init__(json.dumps(errors))
        self.errors = errors


class BoardFacts:
    def __init__(self, data: dict[str, Any]) -> None:
        self.caps = set(data["capabilities"])
        self.device = data["platform"] != "host"
        self.esp = data["platform"] == "esp-idf"
        self.camera = any(item.startswith("camera-") for item in self.caps)
        self.network = any(item == "cellular" or item.startswith(("wifi", "ethernet")) for item in self.caps)


def read_json(path: Path) -> Any:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except OSError as exc:
        raise ConfigError(f"{path.name}: 读不到：{exc.strerror}") from None
    except ValueError as exc:
        raise ConfigError(f"{path.name}: 不是合法 JSON：{exc}") from None


def relative(root: Path, path: Path) -> str:
    try:
        return path.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:
        raise ConfigError(f"{path.name} 必须在仓库里") from None


def registered_platform(target: Any) -> str | None:
    """芯片已属哪个登记平台（boards/ 的 esp-idf、beken、linux、openkit）；不属任何一个时为 None。"""
    for platform, targets in board_registry.PLATFORM_TARGETS.items():
        if target in targets:
            return platform
    return None


def validate_host_board(root: Path, path: Path, data: dict[str, Any]) -> None:
    """主机虚拟板（platform host）和接入期新芯片板（platform rtos）：不进 boards/ 登记表，字段相同。"""
    kind = "主机虚拟板" if data.get("platform") == "host" else "接入期新芯片板"
    missing = sorted(HOST_REQUIRED - data.keys())
    unknown = sorted(data.keys() - HOST_REQUIRED - HOST_OPTIONAL)
    if missing or unknown:
        raise ConfigError(f"{kind}缺字段 {missing} 或有不认识的字段 {unknown}")
    revision = data.get("revision")
    if revision is not None and (not isinstance(revision, str) or not re.fullmatch(r"[A-Za-z0-9.-]{1,15}", revision)):
        raise ConfigError(f"{kind}的 revision 要 1 到 15 个字母、数字、点或连字符")
    if data["schema_version"] != 2:
        raise ConfigError(f"{kind}要 schema_version 2")
    target = data["target"]
    if data["platform"] == "host":
        if target not in HOST_TARGETS:
            raise ConfigError("主机虚拟板要 schema_version 2，target 是 win32 或 linux")
    else:
        if not isinstance(target, str) or not board_registry.ID_PATTERN.fullmatch(target):
            raise ConfigError("接入期新芯片板的 target 写芯片名，小写字母、数字和连字符")
        if target in HOST_TARGETS:
            raise ConfigError(f"target {target} 是主机平台：platform 写 host")
        owner = registered_platform(target)
        if owner:
            raise ConfigError(f"芯片 {target} 已属登记平台 {owner}：platform 写 {owner}，板清单登记到 boards/")
    if not isinstance(data["id"], str) or not board_registry.ID_PATTERN.fullmatch(data["id"]):
        raise ConfigError("板 id 必须是小写连字符")
    if not isinstance(data["capabilities"], list) or len(set(data["capabilities"])) != len(data["capabilities"]):
        raise ConfigError("capabilities 必须是不重复的列表")
    try:
        project = board_registry._resolve_inside(root, data["project_dir"], "project_dir")
    except board_registry.ManifestError as exc:
        raise ConfigError(str(exc)) from None
    if not project.is_dir():
        raise ConfigError(f"project_dir 不存在：{data['project_dir']}")
    variants = data["variants"]
    if not isinstance(variants, list) or sum(1 for v in variants if isinstance(v, dict) and v.get("default") is True) != 1:
        raise ConfigError("variants 里必须恰好一个 default")
    try:
        board_registry.validate_board_facts(root, path, data)
    except board_registry.ManifestError as exc:
        raise ConfigError(str(exc)) from None


def _pin_wiring(board: dict[str, Any]) -> bool:
    """A kernel-managed network selection has no MCU GPIO or memory budget."""
    return "wiring" in board and board.get("platform") != "linux"


def validate(root: Path, board_path: Path, product_path: Path, *,
             variant: str | None = None) -> tuple[dict[str, Any], dict[str, Any]]:
    board, product, _, _, _ = _validate_assembly(root, board_path, product_path, variant=variant)
    return board, product


def _resolve_pair(root: Path, board_path: Path, product_path: Path, *, variant: str | None):
    board = read_json(board_path)
    product = read_json(product_path)
    if not isinstance(board, dict) or not isinstance(product, dict):
        raise ConfigError("清单根节点必须是对象")
    platform = board.get("platform")
    if platform == "host" or platform in PORT_PLATFORMS:
        validate_host_board(root, board_path, board)
    elif platform not in board_registry.PLATFORM_TARGETS:
        known = "、".join(sorted(board_registry.PLATFORM_TARGETS))
        raise ConfigError(f"不认识的平台 {platform!r}：主机虚拟板写 host，新芯片接入期写 rtos，"
                          f"登记平台有 {known}")
    else:
        if board.get("schema_version") != 2:
            raise ConfigError("3.0 生成器只收 schema_version 2 的板清单")
        try:
            if _pin_wiring(board) and not board_path.resolve().is_relative_to((root / "boards").resolve()):
                board = {**board, "project_dir": board_registry.GENERIC_APP}
            board = board_registry.validate_manifest(
                root, board_path, board, board_registry.load_interaction_profiles(root),
                board_registry.load_layout_profiles(root), check_project=platform != "beken").data
        except board_registry.ManifestError as exc:
            raise ConfigError(f"板清单不合格：{exc}") from None
    registry = product_registry.load_interaction_registry(root)
    directory = product_path.parent.name
    if ((_pin_wiring(board) or "sdk_managed" in board or board.get("platform") == "linux")
            and not product_path.resolve().is_relative_to((root / "products").resolve())):
        directory = product.get("id")
    errors = product_registry.validate_product(product, directory, registry)
    if errors:
        raise ConfigError("产品清单不合格：\n  " + "\n  ".join(errors))
    try:
        board = board_registry.select_variant(board, variant)
        return board, product_registry.resolve_product(product, board, registry)
    except ValueError as exc:
        raise ConfigError(f"产品与板不兼容：{exc}") from None


def _strip_yaml_comment(text: str) -> str:
    """Strip an unquoted trailing # comment from a single YAML value line."""
    in_single = False
    in_double = False
    for idx, ch in enumerate(text):
        if ch == "'" and not in_double:
            in_single = not in_single
        elif ch == '"' and not in_single:
            in_double = not in_double
        elif ch == "#" and not in_single and not in_double:
            if idx == 0 or text[idx - 1].isspace():
                return text[:idx].strip()
    return text.strip()


def _unquote_yaml_scalar(value: str) -> str:
    text = _strip_yaml_comment(value)
    if len(text) >= 2 and text[0] == text[-1] and text[0] in ("'", '"'):
        return text[1:-1].strip()
    return text


def parse_esp_hosted_version(yml_path: Path) -> str:
    """Extract the espressif/esp_hosted version constraint from an idf_component.yml."""
    try:
        lines = yml_path.read_text(encoding="utf-8").splitlines()
    except OSError as exc:
        raise ConfigError(f"{yml_path}: 读不到 idf_component.yml：{exc.strerror}") from None
    in_deps = False
    deps_indent = -1
    in_hosted = False
    hosted_indent = -1
    for raw in lines:
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if in_hosted:
            if indent <= hosted_indent:
                in_hosted = False
            else:
                match = re.match(r"^(?:version|'version'|\"version\")\s*:\s*(.*)$", stripped)
                if match:
                    val = _unquote_yaml_scalar(match.group(1))
                    if val:
                        return val
                    raise ConfigError(f"{yml_path}: espressif/esp_hosted 的 version 为空")
                continue
        if in_deps and indent <= deps_indent:
            in_deps = False
        if not in_deps:
            if re.match(r"^(?:dependencies|'dependencies'|\"dependencies\")\s*:\s*(?:#.*)?$", stripped):
                in_deps = True
                deps_indent = indent
            continue
        match = re.match(
            r"^(?:espressif/esp_hosted|'espressif/esp_hosted'|\"espressif/esp_hosted\")\s*:\s*(.*)$",
            stripped,
        )
        if not match:
            continue
        rest = _strip_yaml_comment(match.group(1))
        if not rest:
            in_hosted = True
            hosted_indent = indent
            continue
        if rest.startswith("{") and rest.endswith("}"):
            flow = re.search(
                r"""(?:^|[{,\s])(?:version|'version'|"version")\s*:\s*([^,}]+)""",
                rest,
            )
            if flow:
                val = _unquote_yaml_scalar(flow.group(1))
                if val:
                    return val
            raise ConfigError(f"{yml_path}: espressif/esp_hosted 映射缺少 version 字段")
        val = _unquote_yaml_scalar(rest)
        if val:
            return val
        raise ConfigError(f"{yml_path}: espressif/esp_hosted 版本约束为空")
    raise ConfigError(f"{yml_path}: 未找到 espressif/esp_hosted 依赖声明")


def parse_major_minor(spec: str) -> tuple[int, int]:
    """Parse major.minor from an ESP-IDF component version constraint (==, ^, ~, >=, bare)."""
    clauses = [item.strip() for item in spec.split(",") if item.strip()]
    for clause in clauses:
        if clause.startswith("<"):
            continue
        match = _VERSION_SPEC_RE.fullmatch(clause)
        if match:
            return int(match.group(1)), int(match.group(2))
    raise ConfigError(f"无法从 espressif/esp_hosted 版本约束 {spec!r} 解析主/次版本（major.minor）")


def _resolve_idf_component_yml(root: Path, board: dict[str, Any]) -> Path:
    project_dir = board["project_dir"]
    candidate = root / project_dir / "main" / "idf_component.yml"
    if candidate.is_file():
        return candidate
    if project_dir == board_registry.GENERIC_APP:
        profile = ESP_IDF_PROFILES.get(board["target"])
        if profile:
            fallback = root / "firmware/esp-idf" / profile / "main" / "idf_component.yml"
            if fallback.is_file():
                return fallback
    raise ConfigError(f"找不到工程 {project_dir} 对应的 main/idf_component.yml，无法校验 esp_hosted 协议版本")


def _validate_hosted_protocol_versions(root: Path, board: dict[str, Any]) -> None:
    """Enforce build-time major.minor parity between board manifest and idf_component.yml."""
    if board.get("platform") != "esp-idf":
        return
    declared: list[tuple[str, str]] = []
    coprocessors = board.get("coprocessors")
    if isinstance(coprocessors, dict):
        for key in sorted(coprocessors):
            fw = coprocessors[key].get("firmware", {})
            if fw.get("stack") == "esp-hosted":
                declared.append((f"coprocessors.{key}.firmware.protocol_version", fw["protocol_version"]))
    if "wiring" in board:
        sdio = board["wiring"].get("buses", {}).get("sdio")
        if isinstance(sdio, dict) and "slave_version" in sdio:
            declared.append(("wiring.buses.sdio.slave_version", sdio["slave_version"]))
    if not declared:
        return
    yml_path = _resolve_idf_component_yml(root, board)
    idf_spec = parse_esp_hosted_version(yml_path)
    idf_mm = parse_major_minor(idf_spec)
    rel_yml = relative(root, yml_path) if yml_path.resolve().is_relative_to(root.resolve()) else str(yml_path)
    for source_label, version in declared:
        board_mm = parse_major_minor(version)
        if board_mm != idf_mm:
            raise ConfigError(
                f"ESP-Hosted 协议版本不一致：{source_label}={version} "
                f"(major.minor={board_mm[0]}.{board_mm[1]})，但 {rel_yml} 声明 "
                f"espressif/esp_hosted={idf_spec} (major.minor={idf_mm[0]}.{idf_mm[1]})"
            )


def _select_primary_coprocessor(board: dict[str, Any]) -> tuple[str, dict[str, Any]] | None:
    coprocessors = board.get("coprocessors")
    if not isinstance(coprocessors, dict) or not coprocessors:
        return None
    if "wiring" in board:
        ref = board["wiring"].get("devices", {}).get("network", {}).get("coprocessor")
        if isinstance(ref, str) and ref in coprocessors:
            return ref, coprocessors[ref]
    for key in sorted(coprocessors):
        if coprocessors[key].get("firmware", {}).get("stack") == "esp-hosted":
            return key, coprocessors[key]
    first = sorted(coprocessors)[0]
    return first, coprocessors[first]


def _select_hosted_coprocessor(board: dict[str, Any]) -> tuple[str, dict[str, Any]] | None:
    coprocessors = board.get("coprocessors")
    if not isinstance(coprocessors, dict) or not coprocessors:
        return None
    if "wiring" in board:
        ref = board["wiring"].get("devices", {}).get("network", {}).get("coprocessor")
        if isinstance(ref, str) and ref in coprocessors:
            if coprocessors[ref].get("firmware", {}).get("stack") == "esp-hosted":
                return ref, coprocessors[ref]
    for key in sorted(coprocessors):
        if coprocessors[key].get("firmware", {}).get("stack") == "esp-hosted":
            return key, coprocessors[key]
    return None


# board.json migration.legacy_storage spelling -> the identity engine's enumerator.
FINGERPRINTS = {"upper-colon": "XIAOTAI_FINGERPRINT_UPPER_COLON", "lower-colon": "XIAOTAI_FINGERPRINT_LOWER_COLON"}


def legacy_storage_lines(board: dict[str, Any]) -> list[str]:
    """CMake settings for the storage of firmware shipped before 3.0; none for a board without it."""
    storage = board.get("migration", {}).get("legacy_storage", {})
    lines = []
    if "identity" in storage:
        identity = storage["identity"]
        lines += [
            f'set(XIAOTAI_LEGACY_IDENTITY_SPACE {cmake_string(identity["space"])})',
            f'set(XIAOTAI_LEGACY_IDENTITY_FINGERPRINT {cmake_string(FINGERPRINTS[identity["fingerprint"]])})',
            f'set(XIAOTAI_LEGACY_IDENTITY_CLIENT_PREFIX {cmake_string(identity["client_prefix"])})',
        ]
    if "wifi" in storage:
        lines.append(f'set(XIAOTAI_LEGACY_WIFI_SPACE {cmake_string(storage["wifi"]["space"])})')
    return lines


def cmake_string(value: str) -> str:
    """Safely format a single-line CMake double-quoted string value."""
    for ch in value:
        code = ord(ch)
        if code < 32 or code == 127:
            raise ConfigError(f"CMake 字符串不能包含控制字符：{value!r}")
    escaped = value.replace("\\", "\\\\").replace('"', '\\"').replace("$", "\\$").replace(";", "\\;")
    return f'"{escaped}"'


def _validate_assembly(root, board_path, product_path, *, variant, tirtc=False):
    """Budget exactly the wiring passed to the C generator, including retained legacy drivers."""
    physical, product = _resolve_pair(root, board_path, product_path, variant=variant)
    _validate_hosted_protocol_versions(root, physical)
    isolated = standalone(physical, board_path, product_path, root)
    board = product_build.select(physical, product) if isolated else physical
    report = None
    if _pin_wiring(board):
        report = product_build.budget(board, product, tirtc)
        failures = list(product_build.errors(report))
        if failures:
            raise BudgetError(failures)
    elif board["target"] in board_registry.RAM_LIMITS:
        raise ConfigError("shared memory budget requires wiring")
    return physical, product, board, report, isolated


def need_bits(root: Path) -> dict[str, int]:
    text = (root / NEEDS_HEADER).read_text(encoding="utf-8")
    bits = {name: 1 << int(shift) for name, shift in
            re.findall(r"XIAOTAI_NEED_([A-Z_]+)\s*=\s*1u\s*<<\s*(\d+)", text)}
    if not bits:
        raise ConfigError(f"{NEEDS_HEADER.as_posix()} 里找不到需求位")
    return bits


def product_needs(root: Path, board: dict[str, Any], product: dict[str, Any]) -> list[str]:
    caps = set(board["capabilities"])
    names: set[str] = set()
    for name, device in board["peripherals"].items():
        if name == "touch" and product["interaction"]["profile"] != "touch-full":
            continue
        if name == "display" and product["interaction"]["profile"] == "headless-key":
            continue
        if name == "buttons" and "keys" in board and not any(k["software_readable"] for k in board["keys"]):
            continue
        if device.get("presence") == "required":
            names.update(PERIPHERAL_NEEDS.get(name, ()))
    if BoardFacts(board).network:
        names.add("NETWORK")
    for feature in product["features"]:
        for need in product_registry.FEATURE_CAPABILITIES[feature]:
            names.update(FEATURE_NEEDS.get(need, ()))
    registry = product_registry.load_interaction_registry(root) or {}
    interaction = product["interaction"]
    for table, key in (("profiles", "profile"), ("layouts", "layout")):
        for cap in registry.get(table, {}).get(interaction[key], {}).get("required_capabilities", []):
            names.update(PROFILE_NEEDS.get(cap, ()))
    if interaction.get("voice_control", "display" not in caps):
        names.add("AUDIO_IN")
    bits = need_bits(root)
    unknown = sorted(names - bits.keys())
    if unknown:
        raise ConfigError(f"needs.h 里没有这些需求位：{unknown}")
    return sorted(names, key=lambda item: bits[item])


def firmware_version(root: Path) -> tuple[str, int]:
    """仓库根 VERSION 里的版本和它的构建号；格式不对就拦下，不给占位值。"""
    try:
        text = (root / VERSION_FILE).read_bytes().decode("utf-8", errors="replace")
    except OSError as exc:
        raise ConfigError(f"{VERSION_FILE.as_posix()}: 读不到：{exc.strerror}") from None
    version = text.strip()
    match = VERSION_RE.fullmatch(version)
    if text != version + "\n" or not match or len(version) > VERSION_MAX:
        raise ConfigError(f"{VERSION_FILE.as_posix()} 要一行 x.y.z、x.y.z-rc.N 或 x.y.z-dev（不超过 "
                          f"{VERSION_MAX} 字节，LF 结尾），现在是 {text!r}")
    if match.group(4) == "-dev":
        return version, BUILD_DEV
    if match.group(5):
        return version, int(match.group(5))
    return version, BUILD_RELEASE


def c_string(value: str) -> str:
    """C 字符串字面量；非 ASCII（如中文型号）按 UTF-8 字节写成八进制转义，头文件保持纯 ASCII。"""
    out = []
    for byte in value.encode("utf-8"):
        char = chr(byte)
        if byte < 32 or byte == 127:
            raise ConfigError(f"生成的字符串不能有控制字符：{value!r}")
        out.append(f"\\{byte:03o}" if byte > 127 or char in '"\\?' else char)
    return '"' + "".join(out) + '"'


def board_title(board: dict[str, Any]) -> str:
    """屏上和开机打印用的短板名：设备板写厂商加芯片短名（Waveshare P4），主机虚拟板写型号。"""
    if board["platform"] == "host":
        title = board["model"]
    else:
        chip = board["target"].upper()
        title = f"{board['vendor']} {chip[5:] if chip.startswith('ESP32') and len(chip) > 5 else chip}"
    if len(title.encode("utf-8")) >= 24:
        raise ConfigError(f"板名标题 {title!r} 超过 23 字节（core/desk 的 XIAOTAI_DESK_BOARD_MAX）")
    return title


def standalone(board, board_path, product_path, root):
    return _pin_wiring(board) and (
        not board_path.resolve().is_relative_to((root / "boards").resolve())
        or "display" not in board["capabilities"]
        or product_path.resolve() != (root / COMPANION).resolve())


def ui_stack(board: dict[str, Any], product: dict[str, Any], *, isolated: bool) -> str:
    """Select a renderer family. The runtime scores themes against the installed surface."""
    caps = set(board["capabilities"])
    ui = product["interaction"]
    display = board["peripherals"].get("display", {})
    if "display" not in caps or ui["profile"] == "headless-key" or not display.get("count", 1):
        return "none"
    # Standalone projects use their generated home and do not link the live application.
    if (isolated or product["home"] != "companion" or not {"ai_talk", "call"} <= set(product["features"])
            or ui["profile"] != "touch-full" or ui.get("display_content", "full") != "full"
            or "touch" not in caps or display.get("kind") != "color-lcd"
            or not display.get("full_ui_capable")):
        return "status"
    # Only enable LVGL within the combined coverage of lcd320 and lcd480.
    w, h = display.get("width", 0), display.get("height", 0)
    if (320 <= w < 480 and 240 <= h < 479) or (w >= 480 and w > h >= 320):
        return "lvgl"
    return "status"


def render(root: Path, board_path: Path, product_path: Path, *, tirtc=False,
           variant: str | None = None, ota_identity: tuple[str, int] | None = None) -> dict[str, bytes]:
    physical_board, product, board, report, isolated = _validate_assembly(
        root, board_path, product_path, variant=variant, tirtc=tirtc)
    needs = product_needs(root, board, product)
    bits = need_bits(root)
    mask = sum(bits[name] for name in needs)
    facts = BoardFacts(board)
    components = [name for name, wanted in COMPONENTS if wanted(facts)]
    interaction = product["interaction"]
    voice = interaction.get("voice_control", "display" not in facts.caps)
    timeout = product.get("arbitration", {}).get("ring_timeout_s", 0)
    tier = product_registry.TIER_ORDER[product["tier"]]
    if ota_identity is None:
        version, build = firmware_version(root)
    else:
        # Isolated OTA staging only. run() and the generator CLI always read VERSION.
        version, build = ota_identity
        if (not re.fullmatch(r"3\.0\.(0|[1-9][0-9]{0,4})", version)
                or type(build) is not int or not 0 < build <= 0xFFFFFFFF):
            raise ConfigError("--cloud-ota requires 3.0.x and a positive uint32 build number")
    revision = board.get("revision") or ""
    if ((_pin_wiring(board) or "sdk_managed" in board or board.get("platform") == "linux")
            and not board_path.resolve().is_relative_to((root / "boards").resolve())):
        board_rel = f'external/{board["id"]}/board.json'
    else:
        board_rel = relative(root, board_path)
    product_rel = (relative(root, product_path) if product_path.resolve().is_relative_to((root / "products").resolve())
                   else f'external/{product["id"]}/product.json')
    source = f"{board_rel} + {product_rel} + {VERSION_FILE.as_posix()}"
    values = (
        ("PRODUCT_ID", c_string(product["id"])),
        ("BOARD_ID", c_string(board["id"])),
        ("BOARD_VENDOR", c_string(board["vendor"])),
        ("BOARD_MODEL", c_string(board["model"])),
        ("BOARD_TITLE", c_string(board_title(board))),
        ("BOARD_PLATFORM", c_string(board["platform"])),
        ("BOARD_TARGET", c_string(board["target"])),
        ("BOARD_REVISION", c_string(revision)),
        ("FIRMWARE_VERSION", c_string(version)),
        ("FIRMWARE_BUILD", f"{build}u"),
        ("PRODUCT_TIER", f"{tier}"),
        ("PRODUCT_TIER_NAME", c_string(product["tier"])),
        ("BOARD_TIER_NAME", c_string(board["tier"])),
        ("PRODUCT_HOME", c_string(product["home"])),
        ("PRODUCT_FEATURES", c_string(",".join(product["features"]))),
        ("PRODUCT_PLUGINS", c_string(",".join(product["plugins"]))),
        ("PRODUCT_INTERACTION", c_string(interaction["profile"])),
        ("PRODUCT_LAYOUT", c_string(interaction["layout"])),
        ("PRODUCT_VOICE_CONTROL", "1" if voice else "0"),
        ("PRODUCT_RING_TIMEOUT_S", f"{timeout}"),
    )
    if "sdk_managed" in board:
        values += tuple(product_build.managed_values(board, c_string))
    primary_co = _select_primary_coprocessor(board)
    if primary_co is not None:
        co_key, co = primary_co
        fw = co["firmware"]
        values += (
            ("COPROCESSOR_COUNT", str(len(board["coprocessors"]))),
            ("COPROCESSOR_KEY", c_string(co_key)),
            ("COPROCESSOR_TARGET", c_string(co["target"])),
        )
        if "module" in co:
            values += (("COPROCESSOR_MODULE", c_string(co["module"])),)
        if "flash_bytes" in co:
            values += (("COPROCESSOR_FLASH_BYTES", f'{co["flash_bytes"]}u'),)
        values += (
            ("COPROCESSOR_ROLES", c_string(",".join(co["roles"]))),
            ("COPROCESSOR_BUS", c_string(co["transport"]["bus"])),
            ("COPROCESSOR_STACK", c_string(fw["stack"])),
        )
        if "protocol_version" in fw:
            values += (("COPROCESSOR_PROTOCOL_VERSION", c_string(fw["protocol_version"])),)
        if "app_project" in fw:
            values += (("COPROCESSOR_APP_PROJECT", c_string(fw["app_project"])),)
        values += (("COPROCESSOR_PROVISIONING", c_string(fw["provisioning"])),)
    if _pin_wiring(board):
        sdio_bus = board["wiring"]["buses"].get("sdio")
        if sdio_bus and "slave_version" in sdio_bus:
            values += (("HOSTED_SLAVE_VERSION", c_string(sdio_bus["slave_version"])),)
    flags = {}
    legacy = (board_rel, product_rel) in {(b, p) for b, p, _ in LEGACY_TARGETS}
    display = physical_board["peripherals"].get("display", {})
    if (not legacy or "keys" in physical_board or "display_content" in interaction
            or {"count", "full_ui_capable"} & display.keys()):
        values += tuple(board_codegen.capability_values(physical_board))
    if "display_content" in interaction:
        values += (("PRODUCT_DISPLAY_CONTENT", c_string(interaction["display_content"])),)
    routing = []
    if not legacy:
        flags = {name: name in product["features"] for name in product_registry.FEATURE_CAPABILITIES}
        routing = [("UI_STACK", c_string(ui_stack(board, product, isolated=isolated)))]
        routing.extend(("FEATURE_" + name.upper(), str(int(enabled))) for name, enabled in flags.items())
        values += tuple(routing)
    if isolated:
        shared = product_build.components(product)
        selected = {"xiaotai_port", "xiaotai_hal", "xiaotai_hal_hosted", "xiaotai_hal_camera", *shared}
        # IDF must register all link dependencies even when a board capability is absent.
        required = {"xiaotai_hal_drivers"}
        if selected & {"xiaotai_call", "xiaotai_intercom"}:
            # Intercom shares the call worker. Both require the full cloud API.
            required.update(("xiaotai_call", "xiaotai_media", "xiaotai_rtc", "xiaotai_api",
                             "xiaotai_json", "xiaotai_discovery", "xiaotai_signaling"))
        if selected & {"xiaotai_ai_chat", "xiaotai_contacts"}:
            selected.add("xiaotai_json")
        components = [c for c, wanted in COMPONENTS if c in required or (c in selected and wanted(facts))]
        flags["display"] = "display" in facts.caps
        flags["color"] = board["peripherals"].get("display", {}).get("kind") == "color-lcd"
    values += tuple(("ENABLE_" + k.upper(), str(int(v))) for k, v in flags.items())
    if isolated:
        values += tuple(("BOARD_" + k.upper(), str(v if v is not None else -1))
                        for k, v in report["capacity"].items())
        values += tuple(("ESTIMATED_" + k.upper(), str(v)) for k, v in report["total"].items())
        values += tuple(("SCREEN_" + axis.upper(), str(board["peripherals"].get("display", {}).get(axis, 0)))
                        for axis in ("width", "height"))
        values += (("PRODUCT_APPS", ", ".join("{.name = " + c_string(a) + "}" for a in product["applications"])),)
    guard = "XIAOTAI_PRODUCT_CONFIG_H"
    header = [
        "/* SPDX-License-Identifier: MIT */",
        f"/* Generated by tools/generate_3_0_config.py from {source}.",
        " * Do not edit: change the manifests and run the generator again;",
        " * tools/generate_3_0_config.py --all --check catches hand edits. */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
    ]
    width = max(len(name) for name, _ in values) + len("XIAOTAI_") + 1
    header += [f"#define {'XIAOTAI_' + name:<{width}}{value}" for name, value in values]
    header += [
        f"#define {'XIAOTAI_PRODUCT_NEEDS_MASK':<{width}}0x{mask:08X}u",
        "/* The same bits by name from xiaotai/needs.h: */",
        "#define XIAOTAI_PRODUCT_NEEDS ( \\",
        *[f"    XIAOTAI_NEED_{name} | \\" for name in needs],
        "    0u)",
        "",
        f"#endif /* {guard} */",
        "",
    ]
    board_dir = Path(board_rel).parent.as_posix()
    cmake = [
        "# SPDX-License-Identifier: MIT",
        f"# Generated by tools/generate_3_0_config.py from {source}.",
        "# Do not edit: change the manifests and run the generator again.",
        f'set(XIAOTAI_PRODUCT_ID "{product["id"]}")',
        f'set(XIAOTAI_BOARD_ID "{board["id"]}")',
        f'set(XIAOTAI_BOARD_DIR "{board_dir}")',
        f'set(XIAOTAI_BOARD_PLATFORM "{board["platform"]}")',
        f'set(XIAOTAI_BOARD_TARGET "{board["target"]}")',
        f'set(XIAOTAI_FIRMWARE_VERSION "{version}")',
        f'set(XIAOTAI_FIRMWARE_BUILD {build})',
        f'set(XIAOTAI_PRODUCT_TIER "{product["tier"]}")',
        f'set(XIAOTAI_PRODUCT_NEEDS_MASK "0x{mask:08X}")',
        f'set(XIAOTAI_PRODUCT_NEEDS {" ".join(needs)})',
        "set(XIAOTAI_COMPONENTS",
        *[f"    {name}" for name in components],
        ")",
        "",
    ]
    if "profile_model" in board:
        model = board["profile_model"]
        if len(model) > 47 or set(model) & set('"\\#$'):
            # The profile field cuts off after 47 bytes; CMake drops a definition with # and expands $<...>.
            raise ConfigError(f'profile_model 最长 47 字节，不能含 " \\ # $：{model}')
        cmake.insert(-1, f"set(XIAOTAI_PROFILE_MODEL {cmake_string(model)})")
    files = {HEADER_NAME: "\n".join(header).encode("utf-8")}
    if isolated:
        if flags["display"]:
            files["xiaotai_frame_sink.h"] = product_build.FRAME_SINK_HEADER
            files["xiaotai_home.c"] = product_build.HOME_SOURCE
            files["xiaotai_display_adapter.c"] = board_codegen.DISPLAY_ADAPTER
        files["budget.json"] = (json.dumps(report, indent=2) + "\n").encode()
        cmake.insert(-1, f'set(XIAOTAI_SHARED_COMPONENTS {" ".join(shared)})')
    for key, value in routing:
        cmake.insert(-1, f"set(XIAOTAI_{key} {value})")
    for key, enabled in flags.items():
        cmake.insert(-1, f'set(XIAOTAI_ENABLE_{key.upper()} {int(enabled)})')
    if facts.esp:
        for cap, name in (("camera-h264", "H264"), ("camera-mjpeg", "MJPEG"),
                          ("wifi-hosted", "HOSTED"), ("usb-cdc", "USB_CDC")):
            if cap in facts.caps:
                cmake.insert(-1, f"set(XIAOTAI_APP_{name} ON)")
    if _pin_wiring(board) or "sdk_managed" in board:
        files["xiaotai_board_gen.c"] = board_codegen.render(board, c_string)
        cmake.insert(-1, "set(XIAOTAI_GENERATED_BOARD ON)")
    cmake[-1:-1] = legacy_storage_lines(board)
    if "sdk_managed" in board:
        files["xiaotai_sdk_managed.h"] = board_codegen.managed_header(board, c_string)
        cmake.insert(-1, "set(XIAOTAI_SDK_MANAGED ON)")
    if primary_co is not None:
        co_key, co = primary_co
        fw = co["firmware"]
        cmake.insert(-1, f'set(XIAOTAI_COPROCESSOR_COUNT {len(board["coprocessors"])})')
        cmake.insert(-1, f'set(XIAOTAI_COPROCESSOR_KEY {cmake_string(co_key)})')
        cmake.insert(-1, f'set(XIAOTAI_COPROCESSOR_TARGET {cmake_string(co["target"])})')
        if "module" in co:
            cmake.insert(-1, f'set(XIAOTAI_COPROCESSOR_MODULE {cmake_string(co["module"])})')
        if "flash_bytes" in co:
            cmake.insert(-1, f'set(XIAOTAI_COPROCESSOR_FLASH_BYTES {co["flash_bytes"]})')
        cmake.insert(-1, f'set(XIAOTAI_COPROCESSOR_ROLES {cmake_string(",".join(co["roles"]))})')
        cmake.insert(-1, f'set(XIAOTAI_COPROCESSOR_BUS {cmake_string(co["transport"]["bus"])})')
        cmake.insert(-1, f'set(XIAOTAI_COPROCESSOR_STACK {cmake_string(fw["stack"])})')
        if "protocol_version" in fw:
            cmake.insert(-1, f'set(XIAOTAI_COPROCESSOR_PROTOCOL_VERSION {cmake_string(fw["protocol_version"])})')
        if "app_project" in fw:
            cmake.insert(-1, f'set(XIAOTAI_COPROCESSOR_APP_PROJECT {cmake_string(fw["app_project"])})')
        cmake.insert(-1, f'set(XIAOTAI_COPROCESSOR_PROVISIONING {cmake_string(fw["provisioning"])})')
    if _pin_wiring(board):
        bus = board["wiring"]["buses"].get("sdio")
        hosted_co = _select_hosted_coprocessor(board)
        if bus or hosted_co is not None:
            hosted_lines: list[str] = []
            if bus:
                # Hosted consumes its pins and reset polarity via Kconfig, not the network factory.
                pins = {"RESET_GPIO": bus["reset_pin"], "SDIO_PIN_CLK": bus["clk_pin"], "SDIO_PIN_CMD": bus["cmd_pin"]}
                pins.update({f"SDIO_PIN_D{i}": pin for i, pin in enumerate(bus["data_pins"])})
                hosted_lines.extend(f"CONFIG_ESP_HOSTED_HOST_{key}={value}\n" for key, value in pins.items())
                polarity = bus.get("reset_active_level")
                if polarity == "high":
                    hosted_lines.append("# CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_LOW is not set\n")
                    hosted_lines.append("CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH=y\n")
                elif polarity == "low":
                    hosted_lines.append("CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_LOW=y\n")
                    hosted_lines.append("# CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH is not set\n")
            if hosted_co is not None:
                _, hco = hosted_co
                target_upper = hco["target"].upper()
                hosted_lines.append(f"CONFIG_SLAVE_IDF_TARGET_{target_upper}=y\n")
                hosted_lines.append(f"CONFIG_ESP_HOSTED_CP_TARGET_{target_upper}=y\n")
                transport = hco["transport"]
                bus_line = HOSTED_BUS_KCONFIG.get(transport["bus"])
                if bus_line:
                    hosted_lines.append(bus_line)
                if transport["bus"] == "sdio":
                    if "bus_width" in transport:
                        if transport["bus_width"] == 4:
                            hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_1 is not set\n")
                            hosted_lines.append("CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_4=y\n")
                        else:
                            hosted_lines.append("CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_1=y\n")
                            hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_4 is not set\n")
                    if "clock_khz" in transport:
                        hosted_lines.append(f'CONFIG_ESP_HOSTED_HOST_SDIO_CLK_KHZ={transport["clock_khz"]}\n')
                    if "mode" in transport:
                        if transport["mode"] == "streaming":
                            hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_RX_NONE is not set\n")
                            hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_RX_MAX_SIZE is not set\n")
                            hosted_lines.append("CONFIG_ESP_HOSTED_HOST_SDIO_RX_STREAMING_MODE=y\n")
                        else:
                            hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_RX_NONE is not set\n")
                            hosted_lines.append("CONFIG_ESP_HOSTED_HOST_SDIO_RX_MAX_SIZE=y\n")
                            hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_RX_STREAMING_MODE is not set\n")
            files["xiaotai_hosted.defaults"] = "".join(hosted_lines).encode("ascii")
            if bus and "slave_version" in bus:
                cmake.insert(-1, f'set(XIAOTAI_HOSTED_SLAVE_VERSION "{bus["slave_version"]}")')
        p4 = board["wiring"].get("p4")
        has_dsi = "dsi" in board["wiring"]["buses"]
        if p4 or has_dsi:
            p4_lines: list[str] = []
            if p4:
                rev = p4["revision_min"]
                if rev not in board_wiring.P4_REVISION_CPU_MHZ:
                    raise ConfigError(f"unsupported esp32p4 revision_min: {rev}")
                cpu = p4["cpu_mhz"]
                expected_cpu = board_wiring.P4_REVISION_CPU_MHZ[rev]
                if cpu != expected_cpu:
                    raise ConfigError(f"esp32p4 revision_min {rev} requires {expected_cpu} MHz")
                if rev == 100:
                    p4_lines.extend([
                        "CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y\n",
                        "# CONFIG_ESP32P4_REV_MIN_300 is not set\n",
                        "# CONFIG_ESP32P4_REV_MIN_301 is not set\n",
                        "CONFIG_ESP32P4_REV_MIN_100=y\n",
                    ])
                elif rev == 300:
                    p4_lines.extend([
                        "# CONFIG_ESP32P4_SELECTS_REV_LESS_V3 is not set\n",
                        "# CONFIG_ESP32P4_REV_MIN_100 is not set\n",
                        "CONFIG_ESP32P4_REV_MIN_300=y\n",
                        "# CONFIG_ESP32P4_REV_MIN_301 is not set\n",
                    ])
                elif rev == 301:
                    p4_lines.extend([
                        "# CONFIG_ESP32P4_SELECTS_REV_LESS_V3 is not set\n",
                        "# CONFIG_ESP32P4_REV_MIN_100 is not set\n",
                        "# CONFIG_ESP32P4_REV_MIN_300 is not set\n",
                        "CONFIG_ESP32P4_REV_MIN_301=y\n",
                    ])
                if cpu == 360:
                    p4_lines.extend([
                        "CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360=y\n",
                        "# CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400 is not set\n",
                    ])
                elif cpu == 400:
                    p4_lines.extend([
                        "# CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360 is not set\n",
                        "CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y\n",
                    ])
                flash = board.get("resources", {}).get("flash_bytes")
                if flash in {n * (1 << 20) for n in (4, 8, 16, 32, 64, 128)}:
                    size = f"{flash // (1 << 20)}MB"
                    if size != "16MB":
                        p4_lines.append("# CONFIG_ESPTOOLPY_FLASHSIZE_16MB is not set\n")
                    p4_lines.append(f"CONFIG_ESPTOOLPY_FLASHSIZE_{size}=y\n")
                    p4_lines.append(f'CONFIG_ESPTOOLPY_FLASHSIZE="{size}"\n')
                if "partition_layout" in p4:
                    p4_lines.append("CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y\n")
                    cmake.insert(-1, f'set(XIAOTAI_P4_PARTITION_LAYOUT "{p4["partition_layout"]}")')
                cmake.insert(-1, f"set(XIAOTAI_P4_REVISION_MIN {rev})")
                cmake.insert(-1, f"set(XIAOTAI_P4_CPU_MHZ {cpu})")
            if has_dsi:
                p4_lines.append("CONFIG_LCD_DSI_ISR_CACHE_SAFE=y\n")
                cmake.insert(-1, "set(XIAOTAI_APP_DSI ON)")
            if board["wiring"]["devices"].get("camera", {}).get("driver") == "csi":
                p4_lines.append("CONFIG_CAM_CTLR_MIPI_CSI_ISR_CACHE_SAFE=y\n")
            files["xiaotai_p4.defaults"] = "".join(p4_lines).encode("ascii")
            cmake.insert(-1, "set(XIAOTAI_APP_P4_DEFAULTS ON)")
        s3 = board["wiring"].get("s3")
        if s3:
            files["xiaotai_s3.defaults"] = b"CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y\n"
            cmake.insert(-1, f'set(XIAOTAI_S3_PARTITION_LAYOUT "{s3["partition_layout"]}")')
        if board["wiring"].get("hooks"):
            cmake.insert(-1, "set(XIAOTAI_BOARD_HOOKS ON)")
    elif board["platform"] == "linux":
        files["xiaotai_board_gen.c"] = board_codegen.render_integrated(board, c_string)
        cmake.insert(-1, "set(XIAOTAI_GENERATED_BOARD ON)")
    files[CMAKE_NAME] = "\n".join(cmake).encode("utf-8")
    return files


def main_component_drift(root: Path, board_path: Path, *, variant: str | None = None) -> list[str]:
    """工程 main 组件要求的 3.0 组件必须都在清单生成的组件表里：板子给不起的层，
    main 也不该去要（否则换板或改清单后只在编译期才炸）。没有 main/CMakeLists.txt
    的工程（主机样例）不查。"""
    board = board_registry.select_variant(read_json(board_path), variant)
    if _pin_wiring(board) and not board_path.resolve().is_relative_to((root / "boards").resolve()):
        return []
    main = root / board["project_dir"] / "main" / "CMakeLists.txt"
    if not main.is_file():
        return []
    facts = BoardFacts(board)
    allowed = {name for name, wanted in COMPONENTS if wanted(facts)} | OPTIONAL_MAIN_COMPONENTS
    required = set()
    for block in MAIN_REGISTER_RE.findall(main.read_text(encoding="utf-8")):
        required |= set(MAIN_COMPONENT_RE.findall(block))
    return [f"{relative(root, main)}: main 要了清单没选的组件 {name}（板子能力给不起，或清单漏了）"
            for name in sorted(required - allowed)]


def run(root: Path, board: Path, product: Path, out: Path, check: bool, *, tirtc=False,
        variant: str | None = None) -> list[str]:
    """生成或比对一个目标，返回不一致的说明（空表示一致或已写好）。"""
    files = render(root, board, product, tirtc=tirtc, variant=variant)
    drift = main_component_drift(root, board, variant=variant)
    if drift and not check:
        return drift  # 工程编不过，就一个文件也不写。
    for name, content in files.items():
        target = out / name
        if check:
            current = target.read_bytes() if target.is_file() else None
            if current != content:
                why = "缺文件" if current is None else "内容和清单生成的不一致（手改过或清单改了没重新生成）"
                label = relative(root, target) if target.resolve().is_relative_to(root.resolve()) else target.name
                drift.append(f"{label}: {why}")
        else:
            out.mkdir(parents=True, exist_ok=True)
            if not target.is_file() or target.read_bytes() != content:
                target.write_bytes(content)
    return drift


def utf8_output() -> None:
    """Redirected Windows streams can use a code page narrower than valid paths."""
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="backslashreplace")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="小钛 3.0 清单驱动生成器")
    parser.add_argument("--board", type=Path)
    parser.add_argument("--variant", help="选择板卡变体，省略时使用默认变体")
    parser.add_argument("--product", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--all", action="store_true", help="处理仓库里登记的全部目标")
    parser.add_argument("--check", action="store_true", help="只比对已提交的生成文件，不写")
    parser.add_argument("--root", type=Path, default=ROOT, help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    root = args.root.resolve()
    if args.all:
        if args.variant is not None:
            parser.error("--variant 只能用于单板生成")
        jobs = [(root / b, root / p, root / o) for b, p, o in TARGETS]
    elif args.board and args.product and args.out:
        jobs = [(args.board, args.product, args.out)]
    else:
        parser.error("要么给 --board --product --out，要么给 --all")
    failed = 0
    for board, product, out in jobs:
        label = f"{board.parent.name} + {product.parent.name}"
        try:
            drift = run(root, board, product, out, args.check, variant=args.variant)
        except ConfigError as exc:
            print(f"FAIL {label}: {exc}")
            failed += 1
            continue
        if drift:
            print(f"FAIL {label}:\n  " + "\n  ".join(drift))
            failed += 1
        else:
            print(f"OK   {label}: {'生成文件与清单一致' if args.check else '已生成'}")
    print(f"{'PASS' if not failed else 'FAIL'}：{len(jobs) - failed}/{len(jobs)} 个目标")
    return 1 if failed else 0


if __name__ == "__main__":
    utf8_output()
    sys.exit(main(sys.argv[1:]))
