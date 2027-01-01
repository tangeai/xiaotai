#!/usr/bin/env python3
"""小钛 3.0 清单驱动生成器：读一份 board.json 和一份 product.json，先按板卡登记规则和产品
P1–P7 规则查兼容，再生成构建输入：

  xiaotai_product_config.h  纯 C11 头文件：产品、板、级别、需求位、首页、语音、响铃超时
  xiaotai_product_policy_gen.h  只读策略，消费方先包含 xiaotai/product_policy.h
  xiaotai_3_0.cmake         CMake 片段：同样的值，加上要编进来的 3.0 组件列表和板目录
  xiaotai_board_gen.c       wiring、sdk_managed 或系统集成板的 C11 板表与驱动工厂接线
  xiaotai_sdk_managed.h     BK7258 共享工程的 SDK 外设配置

固件版本只有一个来源：仓库根的 VERSION（x.y.z、x.y.z-rc.N 或 x.y.z-dev）。头文件和 CMake 片段都带上它和
由它定的构建号（-dev 为 0，-rc.N 为 N，正式版为 1000，与 core/protocol 的设备档案同一规则）；
ESP-IDF 工程把它设成 PROJECT_VER，主机样例直接用头文件里的宏。

生成结果只取决于两份清单和 port/include/xiaotai/needs.h，换行一律 LF、不写时间和本机路径，
所以 Windows 和 Linux 上生成的字节相同。--all --check 比对已提交的生成文件，并在内存中为
共享工程的每块登记板生成默认产品配置。两种模式都核对固件工程的 main 组件：它要的 3.0 组件必须都在生成的
组件表里（可选的 TiRTC 后端除外），板子给不起的层 main 不能去要。

  python tools/generate_3_0_config.py --board B [--variant NAME] --product P --out DIR [--check]
  python tools/generate_3_0_config.py --all [--check]    # 只在检查时包含共享工程

只用 Python 标准库，Windows PowerShell 和 Linux/WSL 都能直接跑。"""
from __future__ import annotations

import argparse
import json
import re
import sys
from functools import cached_property
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))

from firmware import board_codegen, board_registry, board_wiring, product_registry, product_build  # noqa: E402
from firmware import product_policy_codegen  # noqa: E402
from firmware.platforms._common import ConfigError, PlatformConfig  # noqa: E402
from firmware.platforms.config import CONFIG_PLUGINS  # noqa: E402
# Keep the profile table and version parsers available to existing build tools.
from firmware.platforms.esp_idf_config import ESP_IDF_PROFILES, parse_esp_hosted_version, parse_major_minor  # noqa: E402

HEADER_NAME = "xiaotai_product_config.h"
POLICY_NAME = "xiaotai_product_policy_gen.h"
CMAKE_NAME = "xiaotai_3_0.cmake"
NEEDS_HEADER = Path("port/include/xiaotai/needs.h")
VERSION_FILE = Path("VERSION")
# core/protocol 的 XIAOTAI_PROTOCOL_VERSION_MAX 是 24（含结尾零）；ESP-IDF 应用描述的版本字段 32。
VERSION_MAX = 23
VERSION_RE = re.compile(r"(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})(-dev|-rc\.([1-9][0-9]{0,2}))?")
BUILD_DEV = 0
BUILD_RELEASE = 1000

# 只列入提交生成文件的目标：(板清单, 产品清单, 生成目录)。共享工程按登记表发现。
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
FEATURE_NEEDS = {"audio": ("AUDIO_IN", "AUDIO_OUT"), "camera": ("CAMERA",), "display": ("DISPLAY",)}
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
    # first-use 枚举这份目录；组件是否启用由平台插件决定。
    ("xiaotai_esp_app", lambda b: "xiaotai_esp_app" in b.platform_components),
)


# 工程的 main 组件按构建开关另加、不进清单生成表的组件（可选的 TiRTC 后端）。
OPTIONAL_MAIN_COMPONENTS = {"xiaotai_rtc_tirtc"}
MAIN_COMPONENT_RE = re.compile(r"\bxiaotai_[a-z0-9_]+\b")
_CMAKE_BRACKET_OPEN_RE = re.compile(r"\[(=*)\[")


def _skip_cmake_comment(text: str, pos: int) -> int:
    """Return index after a CMake # line or #[=[...]=] bracket comment starting at pos."""
    n = len(text)
    if pos + 1 < n and text[pos + 1] == "[":
        match = _CMAKE_BRACKET_OPEN_RE.match(text, pos + 1)
        if match is not None:
            close = "]" + match.group(1) + "]"
            end = text.find(close, match.end())
            return n if end < 0 else end + len(close)
    nl = text.find("\n", pos + 1)
    return n if nl < 0 else nl + 1


def _skip_cmake_string(text: str, pos: int) -> int:
    """Return index after a CMake double-quoted string starting at pos."""
    n = len(text)
    pos += 1
    while pos < n:
        ch = text[pos]
        if ch == "\\":
            pos += 2
            continue
        if ch == '"':
            return pos + 1
        pos += 1
    return n


def _iter_main_register_blocks(text: str):
    """Yield comment-stripped argument bodies of idf_component_register(...) calls."""
    n = len(text)
    i = 0
    while i < n:
        ch = text[i]
        if ch == "#":
            i = _skip_cmake_comment(text, i)
            continue
        if ch == '"':
            i = _skip_cmake_string(text, i)
            continue
        if ch == "\\" and i + 1 < n:
            i += 2
            continue
        if ch.isalpha() or ch == "_":
            j = i + 1
            while j < n and (text[j].isalnum() or text[j] == "_"):
                j += 1
            word = text[i:j]
            k = j
            while k < n and text[k] in " \t":
                k += 1
            if word.lower() == "idf_component_register" and k < n and text[k] == "(":
                buf: list[str] = []
                depth = 1
                pos = k + 1
                while pos < n and depth > 0:
                    c = text[pos]
                    if c == "#":
                        pos = _skip_cmake_comment(text, pos)
                        buf.append("\n")
                    elif c == '"':
                        end = _skip_cmake_string(text, pos)
                        buf.append(text[pos:end])
                        pos = end
                    elif c == "\\" and pos + 1 < n:
                        buf.append(text[pos:pos + 2])
                        pos += 2
                    elif c == "(":
                        depth += 1
                        buf.append(c)
                        pos += 1
                    elif c == ")":
                        depth -= 1
                        if depth > 0:
                            buf.append(c)
                        pos += 1
                    else:
                        buf.append(c)
                        pos += 1
                if depth == 0:
                    yield "".join(buf)
                i = pos
                continue
            i = j
            continue
        i += 1


class BudgetError(ConfigError):
    """Keep machine-readable diagnostics for callers as well as CLI text."""
    def __init__(self, errors: list[dict[str, str]]) -> None:
        super().__init__(json.dumps(errors))
        self.errors = errors


class BoardFacts:
    def __init__(self, data: dict[str, Any]) -> None:
        self.caps = set(data["capabilities"])
        self.device = data["platform"] != "host"
        self.camera = product_registry.has_capability(self.caps, "camera")
        self.network = product_registry.has_capability(self.caps, "network")

        self.plugin = CONFIG_PLUGINS.get(data["platform"])

    @cached_property
    def platform_components(self) -> tuple[str, ...]:
        if self.plugin is None or self.plugin.shared_components is None:
            return ()
        return self.plugin.shared_components(self.caps, self.network)

    def shared_components(self):
        components = [name for name, wanted in COMPONENTS if wanted(self)]
        # New plugins can also supply components outside the built-in catalog.
        return list(dict.fromkeys([*components, *self.platform_components]))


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
    """芯片已属哪个登记平台（boards/ 的实板平台）；不属任何一个时为 None。"""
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
    plugin = CONFIG_PLUGINS.get(board["platform"])
    return "wiring" in board and plugin is not None and plugin.pin_wiring


def validate(root: Path, board_path: Path, product_path: Path, *,
             variant: str | None = None) -> tuple[dict[str, Any], dict[str, Any]]:
    board, product, *_ = _validate_assembly(root, board_path, product_path, variant=variant)
    return board, product


def _resolve_pair(root: Path, board_path: Path, product_path: Path, *, variant: str | None):
    board = read_json(board_path)
    product = read_json(product_path)
    if not isinstance(board, dict) or not isinstance(product, dict):
        raise ConfigError("清单根节点必须是对象")
    platform = board.get("platform")
    if isinstance(platform, str) and (platform == "host" or platform in PORT_PLATFORMS):
        validate_host_board(root, board_path, board)
        plugin = None
    elif not isinstance(platform, str) or platform not in board_registry.PLATFORM_TARGETS:
        known = "、".join(sorted(board_registry.PLATFORM_TARGETS))
        raise ConfigError(f"不认识的平台 {platform!r}：主机虚拟板写 host，新芯片接入期写 rtos，"
                          f"登记平台有 {known}")
    else:
        if board.get("schema_version") != 2:
            raise ConfigError("3.0 生成器只收 schema_version 2 的板清单")
        plugin = CONFIG_PLUGINS.get(platform)
        if plugin is None:
            raise ConfigError(f"登记平台 {platform} 缺少配置生成插件")
        try:
            if (plugin.draft_project is not None and _pin_wiring(board)
                    and not board_path.resolve().is_relative_to((root / "boards").resolve())):
                board = {**board, "project_dir": plugin.draft_project}
            board = board_registry.validate_manifest(
                root, board_path, board, board_registry.load_interaction_profiles(root),
                board_registry.load_layout_profiles(root), check_project=plugin.check_project).data
        except board_registry.ManifestError as exc:
            raise ConfigError(f"板清单不合格：{exc}") from None
    registry = product_registry.load_interaction_registry(root)
    directory = product_path.parent.name
    if (plugin is not None and plugin.supports_external(board)
            and not product_path.resolve().is_relative_to((root / "products").resolve())):
        directory = product.get("id")
    errors = product_registry.validate_product(product, directory, registry)
    if errors:
        raise ConfigError("产品清单不合格：\n  " + "\n  ".join(errors))
    try:
        board = board_registry.select_variant(board, variant)
        return board, product_registry.resolve_product(product, board, registry), plugin
    except ValueError as exc:
        raise ConfigError(f"产品与板不兼容：{exc}") from None


def _select_primary_coprocessor(board: dict[str, Any], preferred_stack: str | None) -> tuple[str, dict[str, Any]] | None:
    coprocessors = board.get("coprocessors")
    if not isinstance(coprocessors, dict) or not coprocessors:
        return None
    if "wiring" in board:
        ref = board["wiring"].get("devices", {}).get("network", {}).get("coprocessor")
        if isinstance(ref, str) and ref in coprocessors:
            return ref, coprocessors[ref]
    if preferred_stack is not None:
        for key in sorted(coprocessors):
            if coprocessors[key].get("firmware", {}).get("stack") == preferred_stack:
                return key, coprocessors[key]
    first = min(coprocessors)
    return first, coprocessors[first]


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
    physical, product, plugin = _resolve_pair(root, board_path, product_path, variant=variant)
    if plugin is not None and plugin.validate is not None:
        plugin.validate(root, physical)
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
    return physical, product, board, report, isolated, plugin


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
    interaction = product["interaction"]
    for feature in product["features"]:
        needs, _ = product_registry.feature_requirements(feature, board, interaction)
        for need in needs:
            names.update(FEATURE_NEEDS.get(need, ()))
    registry = product_registry.load_interaction_registry(root) or {}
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
    plugin = CONFIG_PLUGINS.get(board["platform"])
    if board["platform"] == "host":
        title = board["model"]
    elif plugin is not None and plugin.title is not None:
        title = plugin.title(board)
    else:
        title = f"{board['vendor']} {board['target'].upper()}"
    if len(title.encode("utf-8")) >= 24:
        raise ConfigError(f"板名标题 {title!r} 超过 23 字节（core/desk 的 XIAOTAI_DESK_BOARD_MAX）")
    return title


def standalone(board, board_path, product_path, root):
    """Keep external wiring demos separate from registered live products."""
    return _pin_wiring(board) and (
        not board_path.resolve().is_relative_to((root / "boards").resolve())
        or not product_path.resolve().is_relative_to((root / "products").resolve()))


def check_s31_single_slot(board, isolated):
    if isolated or not product_build.supports_s31_single_slot(board):
        raise ConfigError("--s31-single-slot requires a registered ESP32-S31 without launcher_wifi")


def ui_stack(board: dict[str, Any], product: dict[str, Any], *, isolated: bool) -> str:
    """Select a renderer family. The runtime scores themes against the installed surface."""
    caps = set(board["capabilities"])
    ui = product["interaction"]
    display = board["peripherals"].get("display", {})
    if "display" not in caps or ui["profile"] == "headless-key" or not display.get("count", 1):
        return "none"
    # Standalone projects use their generated home and do not link the live application.
    if (isolated or not {"ai_talk", "call"} <= set(product["features"])
            or display.get("kind") != "color-lcd" or not display.get("full_ui_capable")):
        return "status"
    w, h = display.get("width", 0), display.get("height", 0)
    if "touch" not in caps:
        # Resolution falls back to display-key. Only an explicit status
        # request opts out of the matching dual-eye renderer.
        dual_eye = display.get("color_bits") == 16 and (w, h) == (320, 160)
        return "lvgl" if dual_eye and ui.get("display_content") != "status" else "status"
    if ui["profile"] != "touch-full" or ui.get("display_content", "full") != "full":
        return "status"
    # The compact RGB565 theme also covers square and portrait surfaces.
    compact = display.get("color_bits") == 16 and 300 <= w <= h <= 480
    if compact or (320 <= w < 480 and 240 <= h < 479) or (w >= 480 and w > h >= 320):
        return "lvgl"
    return "status"


def _dvp_route(board: dict, files: dict[str, bytes]) -> None:
    # Use the selected wiring, including external boards and product pruning.
    # The port needs only electrical facts, never the HAL camera descriptor.
    camera = board.get("wiring", {}).get("devices", {}).get("camera", {})
    if camera.get("driver") == "dvp" and "xiaotai_board_gen.c" in files:
        fields = ("data_pins", "vsync_pin", "href_pin", "pclk_pin", "xclk_pin",
                  "xclk_hz", "xclk_timer", "xclk_channel")
        route = board_codegen.literal([camera[key] for key in fields])
        files["xiaotai_dvp_route.h"] = (
            "// SPDX-License-Identifier: MIT\n#pragma once\n#define XIAOTAI_DVP_ROUTE " + route + "\n"
        ).encode("ascii")
        files["xiaotai_board_gen.c"] += (
            b'\n#include "bus_idf.h"\n#include "camera_query.h"\n'
            b'const xiaotai_chip_query_t xiaotai_camera_query = xiaotai_chip_query;\n'
        )


def feature_routing(board, product, isolated, legacy):
    flags = {name: name in product["features"] for name in product_registry.FEATURE_CAPABILITIES}
    if legacy:
        return [("FEATURE_REMOTE_CONTROL", str(int(flags["remote_control"])))], {}
    routing = [("UI_STACK", c_string(ui_stack(board, product, isolated=isolated)))]
    routing.extend(("FEATURE_" + name.upper(), str(int(value))) for name, value in flags.items())
    # Managed project compatibility. Do not create new ENABLE aliases.
    aliases = {name: flags[name] for name in ("call", "wechat", "ai_talk", "room", "live_view", "video_call")}
    return routing, aliases


def _product_cmake_defaults(product, defaults, legacy):
    if not legacy:
        yield from product_build.compile_defaults(defaults)
    local = product["interaction_policy"]["voice"].get("local", {})
    if "wake_words" in local:
        # A defined empty string is distinct from an absent product setting.
        words = ";".join(local["wake_words"])
        yield f'set(XIAOTAI_WAKE_WORDS "{words}")'


def render(root: Path, board_path: Path, product_path: Path, *, tirtc=False,
           variant: str | None = None, ota_identity: tuple[str, int] | None = None) -> dict[str, bytes]:
    physical_board, product, board, report, isolated, plugin = _validate_assembly(
        root, board_path, product_path, variant=variant, tirtc=tirtc)
    needs = product_needs(root, board, product)
    bits = need_bits(root)
    mask = sum(bits[name] for name in needs)
    facts = BoardFacts(board)
    interaction = product["interaction"]
    defaults = product_build.runtime_defaults(product)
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
    if (plugin is not None and plugin.supports_external(board)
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
        ("AP_GUIDE_PROMPT", c_string(product["ap_guide_prompt"])),
        ("PRODUCT_INTERACTION", c_string(interaction["profile"])),
        ("PRODUCT_LAYOUT", c_string(interaction["layout"])),
        *defaults,
    )
    config = plugin.render(board, c_string) if plugin is not None else PlatformConfig()
    values += tuple(config.header_values)
    primary_co = _select_primary_coprocessor(board, plugin.preferred_stack if plugin else None)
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
    legacy = (board_rel, product_rel) in {(b, p) for b, p, _ in LEGACY_TARGETS}
    display = physical_board["peripherals"].get("display", {})
    if (not legacy or "keys" in physical_board or "display_content" in interaction
            or {"count", "full_ui_capable"} & display.keys()):
        values += tuple(board_codegen.capability_values(physical_board))
    if "display_content" in interaction:
        values += (("PRODUCT_DISPLAY_CONTENT", c_string(interaction["display_content"])),)
    if not legacy:
        # Boot entries can consume generated configuration, but cannot include
        # the framework policy contract. Project the same normalized field.
        discovery = product["branding"]["discovery_url"]
        values += (("PRODUCT_DISCOVERY_URL", c_string(discovery) if discovery else "NULL"),)
    routing, flags = feature_routing(board, product, isolated, legacy)
    values += tuple(routing)
    if isolated:
        shared = product_build.components(product)
        selected = {"xiaotai_port", "xiaotai_hal", "xiaotai_hal_hosted", "xiaotai_hal_camera", *shared}
        required = plugin.standalone_requires(selected) if plugin.standalone_requires else set()
        components = [c for c, wanted in COMPONENTS if c in required or (c in selected and wanted(facts))]
        flags["display"] = "display" in facts.caps
        flags["color"] = board["peripherals"].get("display", {}).get("kind") == "color-lcd"
    else:
        components = facts.shared_components()
        if plugin is not None and plugin.product_components is not None:
            components = plugin.product_components(product, components)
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
        *_product_cmake_defaults(product, defaults, legacy),
        "",
    ]
    if "profile_model" in board:
        model = board["profile_model"]
        if len(model.encode("utf-8")) > 47 or set(model) & set('"\\#$'):
            # The profile field cuts off after 47 bytes; CMake drops a definition with # and expands $<...>.
            raise ConfigError(f'profile_model 最长 47 字节，不能含 " \\ # $：{model}')
        cmake.insert(-1, f"set(XIAOTAI_PROFILE_MODEL {cmake_string(model)})")
    files = {HEADER_NAME: "\n".join(header).encode("utf-8"),
             POLICY_NAME: product_policy_codegen.render(product, c_string)}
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
    files.update(config.files)
    _dvp_route(board, files)
    cmake[-1:-1] = config.board_cmake
    cmake[-1:-1] = legacy_storage_lines(board)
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
    cmake[-1:-1] = config.sdk_cmake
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
    allowed = set(facts.shared_components()) | OPTIONAL_MAIN_COMPONENTS
    required = set()
    for block in _iter_main_register_blocks(main.read_text(encoding="utf-8")):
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
                # Renderers encode UTF-8 with LF. Binary I/O preserves LF even on Windows.
                target.write_bytes(content)
    return drift


def check_shared(root: Path, board: Path, product: Path) -> list[str]:
    """共享工程没有可供比对的固定生成目录，逐板验证生成结果，不写入工程。"""
    files = render(root, board, product)
    drift = main_component_drift(root, board)
    required = [HEADER_NAME, POLICY_NAME, CMAKE_NAME]
    data = read_json(board)
    plugin = CONFIG_PLUGINS.get(data["platform"])
    if plugin is not None and ("wiring" in data or not plugin.pin_wiring):
        required.append("xiaotai_board_gen.c")
    for name in required:
        if not files.get(name):
            drift.append(f"{name}: 共享工程缺少生成内容")
    return drift


def utf8_output() -> None:
    """Redirected Windows streams can use a code page narrower than valid paths."""
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="backslashreplace")


def all_jobs(root: Path, *, check: bool):
    jobs = [(Path(b).parent.name, root / b, root / p, root / o) for b, p, o in TARGETS]
    if check:
        boards = board_registry.load_boards(root)
        jobs.extend((b.id, b.manifest_path, root / board_registry.default_product(b), None) for b in boards
                    if b.data["schema_version"] == 2 and b.project_dir not in board_registry.LEGACY_PROJECTS.values())
    return jobs


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="小钛 3.0 清单驱动生成器")
    parser.add_argument("--board", type=Path)
    parser.add_argument("--variant", help="选择板卡变体，省略时使用默认变体")
    parser.add_argument("--product", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--all", action="store_true", help="处理已提交的生成目标，检查时还包含共享工程板")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="只检查，不写文件")
    mode.add_argument("--write", action="store_false", dest="check", help="写入生成文件（默认）")
    parser.add_argument("--root", type=Path, default=ROOT, help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    root = args.root.resolve()
    if args.all:
        if args.variant is not None:
            parser.error("--variant 只能用于单板生成")
        try:
            jobs = all_jobs(root, check=args.check)
        except board_registry.ManifestError as exc:
            print(f"FAIL 板卡登记表: {exc}")
            return 1
    elif args.board and args.product and args.out:
        jobs = [(args.board.parent.name, args.board, args.product, args.out)]
    else:
        parser.error("要么给 --board --product --out，要么给 --all")
    failed = 0
    for name, board, product, out in jobs:
        label = f"{name} + {product.parent.name}"
        try:
            if out is None:
                drift = check_shared(root, board, product)
                status = "共享工程配置生成检查通过"
            else:
                drift = run(root, board, product, out, args.check, variant=args.variant)
                status = "生成文件与清单一致" if args.check else "已生成"
        except ConfigError as exc:
            print(f"FAIL {label}: {exc}")
            failed += 1
            continue
        if drift:
            print(f"FAIL {label}:\n  " + "\n  ".join(drift))
            failed += 1
        else:
            print(f"OK   {label}: {status}")
    print(f"{'PASS' if not failed else 'FAIL'}：{len(jobs) - failed}/{len(jobs)} 个目标")
    return 1 if failed else 0


if __name__ == "__main__":
    utf8_output()
    sys.exit(main(sys.argv[1:]))
