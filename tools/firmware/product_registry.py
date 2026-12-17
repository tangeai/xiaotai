"""product.json 校验：只写产品选择，并与所引用板子的 board.json 交叉核对。

规则编号对应 docs/architecture/07-board与product配置职责说明.md 的 P1～P7。
板子是硬约束：产品只能在板子的能力范围内选，冲突时打回 product.json。
"""

from __future__ import annotations

import json
import re
from pathlib import Path
from typing import Any

SCHEMA_VERSION = 1
NAME_PATTERN = re.compile(r"^[a-z0-9]+(?:[_-][a-z0-9]+)*$")
ID_PATTERN = re.compile(r"^[a-z0-9]+(?:-[a-z0-9]+)*$")
TIER_ORDER = {"T1": 1, "T2": 2, "T3": 3}

REQUIRED = {"schema_version", "id", "board", "tier", "applications", "home", "features", "interaction"}
OPTIONAL = {"arbitration", "plugins"}
INTERACTION_FIELDS = {"profile", "layout", "voice_control"}
ARBITRATION_FIELDS = {"policy", "ring_timeout_s"}

# P2：这些是硬件事实，属于 board.json。
HARDWARE_KEYS = {
    "pin", "pins", "gpio", "gpios", "part", "chip", "target", "platform", "sdk",
    "resources", "flash_bytes", "psram_bytes", "sram_bytes", "peripherals",
    "capabilities", "project_dir", "i2c", "i2s", "spi", "uart", "sdio",
}
HARDWARE_KEY_RE = re.compile(r"(_pin|_pins|_gpio|_port_num)$|^(gpio|pin)_")
CHIP_VALUE_RE = re.compile(
    r"\b(esp32[a-z0-9]*|bk7\d{3}[a-z]?|rv11\d\d|es8311|es7210|st7789|ili9\d{3}[a-z]?|aw88298|gc0308)\b",
    re.IGNORECASE,
)

# P4：功能需要的板子能力。只收职责说明里写明的功能；新增功能先在这里登记并经评审。
# "camera" 表示任一摄像头能力（camera-mjpeg 或 camera-h264）。
FEATURE_CAPABILITIES = {
    "call": ("audio",),
    "wechat": ("audio",),
    "ai_talk": ("audio",),
    "room": ("audio",),
    "live_view": ("camera",),
    "video_call": ("audio", "camera"),
}
# P5：单色小屏（board.json 里 display.kind 为 text-oled）只走精简显示。
TEXT_OLED_LAYOUTS = ("compact", "none")
# P6：可选插件与条件；T1 产品一律不带插件。
PLUGIN_RULES = {"lua": {"capabilities": ("display",), "min_tier": "T2"}}
# P7：缺省为手机式；改用其他策略先在这里登记并经评审。
ARBITRATION_POLICIES = {"phone"}


def walk(value: Any, trail: str = ""):
    if isinstance(value, dict):
        for key, item in value.items():
            path = f"{trail}.{key}" if trail else key
            yield path, key, item
            yield from walk(item, path)
    elif isinstance(value, list):
        for index, item in enumerate(value):
            path = f"{trail}[{index}]"
            yield path, None, item
            yield from walk(item, path)


def load_interaction_registry(root: Path) -> dict[str, Any] | None:
    path = root / "product" / "interaction" / "profiles.json"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return data if isinstance(data, dict) else None


def board_view(board: dict[str, Any]) -> tuple[set[str], dict[str, Any] | None]:
    """返回板子的能力集合；schema 1 的板子还返回默认装配（其中仍写着交互与布局）。"""
    capabilities = set(board.get("capabilities") or [])
    default = None
    if board.get("schema_version") == 1:
        default = next((v for v in board.get("variants", []) if isinstance(v, dict) and v.get("default")), None)
    return capabilities, default


def has_capability(capabilities: set[str], need: str) -> bool:
    if need == "camera":
        return any(item.startswith("camera-") for item in capabilities)
    return need in capabilities


def validate_product(
    data: Any,
    directory_name: str,
    boards: dict[str, dict[str, Any]],
    registry: dict[str, Any] | None,
) -> list[str]:
    errors: list[str] = []
    if not isinstance(data, dict):
        return ["清单根节点必须是对象"]

    # P2 只写产品
    for trail, key, value in walk(data):
        if key and (key in HARDWARE_KEYS or HARDWARE_KEY_RE.search(key)):
            errors.append(f"P2 {trail} 是硬件事实，product.json 只写产品选择")
        elif isinstance(value, str) and key not in ("id", "board") and CHIP_VALUE_RE.search(value):
            errors.append(f"P2 {trail} 写了芯片或器件型号 {value!r}，应写进 board.json")
    if errors:
        return errors

    # P1 格式
    missing = sorted(REQUIRED - data.keys())
    unknown = sorted(data.keys() - REQUIRED - OPTIONAL)
    if missing:
        errors.append(f"P1 缺少字段：{'、'.join(missing)}")
    if unknown:
        errors.append(f"P1 不认识的字段：{'、'.join(unknown)}")
    if data.get("schema_version") != SCHEMA_VERSION:
        errors.append(f"P1 schema_version 必须是 {SCHEMA_VERSION}")
    product_id = data.get("id")
    if not isinstance(product_id, str) or not ID_PATTERN.fullmatch(product_id):
        errors.append("P1 id 必须是小写连字符")
    elif product_id != directory_name:
        errors.append(f"P1 id {product_id} 与目录名 {directory_name} 不一致")
    board_id = data.get("board")
    board = boards.get(board_id) if isinstance(board_id, str) else None
    if not isinstance(board_id, str) or not board_id:
        errors.append("P1 缺少 board 字段")
    elif board is None:
        errors.append(f"P1 引用的板 {board_id} 不存在")
    if missing or unknown or board is None:
        return errors

    applications = data["applications"]
    features = data["features"]
    plugins = data.get("plugins", [])
    for label, items in (("applications", applications), ("features", features), ("plugins", plugins)):
        if not isinstance(items, list) or not all(isinstance(i, str) and NAME_PATTERN.fullmatch(i) for i in items):
            errors.append(f"P1 {label} 必须是小写名称列表")
        elif len(items) != len(set(items)):
            errors.append(f"P1 {label} 有重复项")
    if isinstance(applications, list) and not applications:
        errors.append("P1 applications 不能为空")
    if data["home"] not in (applications if isinstance(applications, list) else []):
        errors.append("P1 home 必须是 applications 里的一项")
    interaction = data["interaction"]
    if not isinstance(interaction, dict) or set(interaction) - INTERACTION_FIELDS or not {"profile", "layout"} <= set(interaction):
        errors.append("P1 interaction 只写 profile、layout 和可选的 voice_control")
        return errors
    if "voice_control" in interaction and not isinstance(interaction["voice_control"], bool):
        errors.append("P1 interaction.voice_control 必须是 true 或 false")
    arbitration = data.get("arbitration", {"policy": "phone"})
    if not isinstance(arbitration, dict) or set(arbitration) - ARBITRATION_FIELDS:
        errors.append("P1 arbitration 只写 policy 和可选的 ring_timeout_s")
        arbitration = {}
    if errors:
        return errors

    capabilities, default_variant = board_view(board)

    # P3 级别不越级
    tier = data["tier"]
    if tier not in TIER_ORDER:
        errors.append(f"P3 tier 只能是 T1、T2、T3，实际是 {tier!r}")
    elif board.get("tier") in TIER_ORDER and TIER_ORDER[tier] > TIER_ORDER[board["tier"]]:
        errors.append(f"P3 产品按 {tier} 出包，高于板子的 {board['tier']}")

    # P4 能力闭环：交互与布局按现有登记表，功能按上表
    profile, layout = interaction["profile"], interaction["layout"]
    if registry is None:
        errors.append("P4 读不到交互与布局登记表 product/interaction/profiles.json")
    else:
        for kind, name, table in (("交互配置档", profile, registry.get("profiles", {})),
                                  ("布局档", layout, registry.get("layouts", {}))):
            if name not in table:
                errors.append(f"P4 未登记的{kind} {name!r}")
                continue
            lacking = sorted(set(table[name].get("required_capabilities", [])) - capabilities)
            if lacking:
                errors.append(f"P4 {kind} {name} 需要板子具备：{'、'.join(lacking)}")
    for feature in features:
        needs = FEATURE_CAPABILITIES.get(feature)
        if needs is None:
            errors.append(f"P4 未登记的功能 {feature!r}：先在功能与能力对照表里登记")
            continue
        lacking = [need for need in needs if not has_capability(capabilities, need)]
        if lacking:
            errors.append(f"P4 功能 {feature} 需要板子具备：{'、'.join(lacking)}")
    if default_variant is not None:
        # schema 1 的板子在迁移期里仍写着交互与布局，两边必须一致，避免双写分叉。
        for field, value in (("interaction_profile", profile), ("layout_profile", layout)):
            if default_variant.get(field) != value:
                errors.append(f"P4 与 board.json 默认装配的 {field}={default_variant.get(field)!r} 不一致")

    # P5 交互降级可达
    headless = "display" not in capabilities
    if headless and layout != "none":
        errors.append("P5 板子无屏，layout 必须是 none")
    voice = interaction.get("voice_control", headless)
    if not ({"display", "touch", "buttons"} & capabilities) and not voice:
        errors.append("P5 板子没有屏、触摸和按键，必须启用 voice_control")
    if voice and "audio" not in capabilities:
        errors.append("P5 启用 voice_control 需要板子具备 audio")
    display = (board.get("peripherals") or {}).get("display") or {}
    if display.get("kind") == "text-oled" and layout not in TEXT_OLED_LAYOUTS:
        errors.append(f"P5 板子是单色小屏（text-oled），只走精简显示：layout 只能是 {' 或 '.join(TEXT_OLED_LAYOUTS)}")

    # P6 插件条件
    if tier == "T1" and plugins:
        errors.append(f"P6 T1 产品不带插件（lua 等），实际写了：{'、'.join(map(str, plugins))}")
    for plugin in plugins:
        rule = PLUGIN_RULES.get(plugin)
        if rule is None:
            errors.append(f"P6 未登记的插件 {plugin!r}")
            continue
        lacking = [need for need in rule["capabilities"] if need not in capabilities]
        if lacking or TIER_ORDER.get(tier, 0) < TIER_ORDER[rule["min_tier"]]:
            errors.append(f"P6 插件 {plugin} 需要有屏且级别不低于 {rule['min_tier']}")

    # P7 仲裁策略
    policy = arbitration.get("policy", "phone")
    if policy not in ARBITRATION_POLICIES:
        errors.append(f"P7 仲裁策略 {policy!r} 未登记；缺省为手机式，改用其他策略要先经评审登记")
    timeout = arbitration.get("ring_timeout_s")
    if timeout is not None and (type(timeout) is not int or timeout <= 0):
        errors.append("P7 ring_timeout_s 必须是正整数")
    return errors
