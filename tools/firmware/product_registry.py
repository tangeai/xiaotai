"""product.json 校验：先检查纯产品，再按调用方给定的板清单解析。

规则编号对应 docs/framework/architecture/prd-framework-architecture.md 第 8 节。
必需能力不足时拒绝该组合；可选功能、插件和交互偏好按能力裁剪。
"""

from __future__ import annotations

import json
import re
from functools import lru_cache
from pathlib import Path
from typing import Any

from . import board_registry, product_policy
from .platforms._common import SCHEMA_DIR

# The first-use wizard still emits v2 manifests.
SCHEMA_VERSION = 2
SCHEMA_VERSIONS = (SCHEMA_VERSION, 3)
NAME_PATTERN = re.compile(r"^[a-z0-9]+(?:[_-][a-z0-9]+)*$")
ID_PATTERN = re.compile(r"^[a-z0-9]+(?:-[a-z0-9]+)*$")
TIER_ORDER = {"T1": 1, "T2": 2, "T3": 3}

REQUIRED = {"schema_version", "id", "applications", "home", "required_features", "optional_features", "interaction"}
OPTIONAL = {"arbitration", "plugins", "ap_guide_prompt"}
INTERACTION_FIELDS = {"profile", "layout", "voice_control", "display_content"}
DISPLAY_CONTENT = ("full", "status", "eyes", "custom", "none")
ARBITRATION_FIELDS = {"policy", "ring_timeout_s"}

# P2：这些是硬件事实，属于 board.json。
HARDWARE_KEYS = {
    "board", "board_id", "vendor", "model", "tier", "pin", "pins", "gpio", "gpios", "part",
    "chip", "target", "platform", "sdk",
    "resources", "flash_bytes", "psram_bytes", "sram_bytes", "peripherals",
    "capabilities", "project_dir", "i2c", "i2s", "spi", "uart", "sdio",
}
HARDWARE_KEY_RE = re.compile(r"(_pin|_pins|_gpio|_port_num)$|^(gpio|pin)_")
CHIP_VALUE_RE = re.compile(
    r"(?<![a-z0-9])(?:esp32[a-z0-9]*|esp-idf|bk7\d{3}[a-z]?|rv11\d\d|es8311|es7210|st7789(?:v2)?|"
    r"ili9\d{3}[a-z]?|aw88298|gc0308|gc2145|ov5640|ov5647|esp-mosaico|mosaico|szpi|xmini|"
    r"(?:gpio|pin)[ _-]*\d+|pca9557|axp2101|inmp441|max98357a|st7796|st7701|co5300|ssd1306|"
    r"ft6336|ft5x06|gt911|cst816|cst820|cst92\d+|gc9d01|freertos|armino|esp_heap_caps|heap_caps|"
    r"mgkfb|luckfox|mis5001|lf40-720720-ark|goodix capacitive touchscreen|"
    r"esp_lcd|sf32[a-z0-9]*|espressif|beken|waveshare|lckfb|m5stack|cores3|win32|linux|s31|p4|s3|c3|c6)(?![a-z0-9])"
    r"|乐鑫|微雪|立创|实战派",
    re.IGNORECASE,
)

# P4：功能需要的板子能力。只收职责说明里写明的功能；新增功能先在这里登记并经评审。
# "camera" 表示任一摄像头能力（camera-mjpeg 或 camera-h264）。
# VIDEO_PATH 是待解析的二选一需求，不是板表可声明的能力。
VIDEO_PATH = "video-path"
FEATURE_CAPABILITIES = {
    "call": ("audio",),
    "wechat": ("audio",),
    "ai_talk": ("audio",),
    "room": ("audio",),
    "live_view": ("camera", "network"),
    "remote_control": ("network",),
    "video_call": ("audio", VIDEO_PATH),
}
# P6：可选插件与条件；T1 产品一律不带插件。
PLUGIN_RULES = {"lua": {"capabilities": ("display",), "min_tier": "T2"}}
# P5：大布局需在两个方向都能容纳大号控件。
LARGE_MIN_EDGE = 400
# P7：缺省为手机式；改用其他策略先在这里登记并经评审。
ARBITRATION_POLICIES = product_policy.ARBITRATION_POLICIES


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


def has_capability(capabilities: set[str], need: str) -> bool:
    if need == "network":
        return any(item == "network" or item.startswith(("wifi", "ethernet")) for item in capabilities)
    if need == "camera":
        return any(item.startswith("camera-") for item in capabilities)
    return need in capabilities


def validate_product(
    data: Any,
    directory_name: str,
    registry: dict[str, Any] | None,
) -> list[str]:
    errors: list[str] = []
    if not isinstance(data, dict):
        return ["清单根节点必须是对象"]

    # P2 只写产品
    for trail, key, value in walk(data):
        if key and (key.lower() in HARDWARE_KEYS or HARDWARE_KEY_RE.search(key.lower()) or CHIP_VALUE_RE.search(key)):
            errors.append(f"P2 {trail} 是硬件事实，product.json 只写产品选择")
        elif isinstance(value, str) and CHIP_VALUE_RE.search(value):
            errors.append(f"P2 {trail} 写了厂商、板卡、芯片或器件型号 {value!r}，应写进 board.json")
    if errors:
        return errors

    # P1 格式
    missing = sorted(REQUIRED - data.keys())
    version = data.get("schema_version")
    unknown = sorted(data.keys() - REQUIRED - OPTIONAL - (product_policy.SCHEMA.keys() if version == 3 else set()))
    if missing:
        errors.append(f"P1 缺少字段：{'、'.join(missing)}")
    if unknown:
        errors.append(f"P1 不认识的字段：{'、'.join(unknown)}")
    if not product_policy.valid_ap_guide_prompt(data.get("ap_guide_prompt", "")):
        errors.append("P1 ap_guide_prompt 必须为空或为 product/assets/audio/prompts 中的 WAV 文件名")
    if type(version) is not int or version not in SCHEMA_VERSIONS:
        errors.append("P1 schema_version 必须是 2 或 3")
    product_id = data.get("id")
    if not isinstance(product_id, str) or not ID_PATTERN.fullmatch(product_id):
        errors.append("P1 id 必须是小写连字符")
    elif product_id != directory_name:
        errors.append(f"P1 id {product_id} 与目录名 {directory_name} 不一致")
    if errors:
        return errors

    applications = data["applications"]
    plugins = data.get("plugins", [])
    for label in ("applications", "required_features", "optional_features", "plugins"):
        items = data.get(label, [])
        if not isinstance(items, list) or not all(isinstance(i, str) and NAME_PATTERN.fullmatch(i) for i in items):
            errors.append(f"P1 {label} 必须是小写名称列表")
        elif len(items) != len(set(items)):
            errors.append(f"P1 {label} 有重复项")
    if isinstance(applications, list) and not applications:
        errors.append("P1 applications 不能为空")
    if data["home"] not in (applications if isinstance(applications, list) else []):
        errors.append("P1 home 必须是 applications 里的一项")
    interaction = data["interaction"]
    arbitration = data.get("arbitration", {})
    if version == 3:
        errors.extend(product_policy.validate(data))
    else:
        if (not isinstance(interaction, dict) or set(interaction) - INTERACTION_FIELDS
                or not {"profile", "layout"} <= set(interaction)):
            errors.append("P1 interaction 只写 profile、layout 和可选的 voice_control、display_content")
            return errors
        if "display_content" in interaction and interaction["display_content"] not in DISPLAY_CONTENT:
            errors.append(f"P1 interaction.display_content 必须是 {'、'.join(DISPLAY_CONTENT)} 之一")
        if "voice_control" in interaction and not isinstance(interaction["voice_control"], bool):
            errors.append("P1 interaction.voice_control 必须是 true 或 false")
        if not isinstance(arbitration, dict) or set(arbitration) - ARBITRATION_FIELDS:
            errors.append("P1 arbitration 只写 policy 和可选的 ring_timeout_s")
        elif arbitration.get("policy", "phone") != "phone":
            errors.append("P7 schema_version 2 的仲裁策略必须是 phone")
        elif "ring_timeout_s" in arbitration:
            timeout = arbitration["ring_timeout_s"]
            if type(timeout) is not int or not 5 <= timeout <= 180:
                errors.append("P7 ring_timeout_s 必须是 5..180 的整数")
    if errors:
        return errors

    required, optional = data["required_features"], data["optional_features"]
    if set(required) & set(optional):
        errors.append("P1 必需功能和可选功能不能重复")
    for feature in required + optional:
        if feature not in FEATURE_CAPABILITIES:
            errors.append(f"P4 未登记的功能 {feature!r}")
    voice = interaction.get("voice", {})
    if "wake_words" in voice.get("local", {}) and (
            voice.get("enabled") is False or not _has_audio_feature(required + optional)):
        errors.append("P5 interaction.voice.local.wake_words 需要启用语音并声明音频功能")
    if registry is None:
        errors.append("P4 读不到交互与布局登记表")
    else:
        for field, table in (("profile", "profiles"), ("layout", "layouts")):
            if version == 3 and (field not in interaction or (field == "layout" and interaction[field] == "auto")):
                continue
            name = interaction[field]
            if not isinstance(name, str) or name not in registry.get(table, {}):
                errors.append(f"P4 未登记的 {field} {name!r}")
    for plugin in plugins:
        if plugin not in PLUGIN_RULES:
            errors.append(f"P6 未登记的插件 {plugin!r}")

    return errors


@lru_cache(maxsize=4)
def _video_decoders(path: Path, mtime_ns: int, size: int, inode: int) -> dict[str, list[str]]:
    """按路径、修改时间、大小和文件编号缓存，区分同一时间戳下的改写和替换。"""
    return json.loads(path.read_text(encoding="utf-8")).get("video_decoders", {})


def _can_receive_video(board: dict[str, Any]) -> bool:
    display = board.get("peripherals", {}).get("display", {})
    if ("display" not in board["capabilities"] or display.get("presence") not in ("required", "optional")
            or display.get("kind") != "color-lcd" or display.get("color_bits") == 1):
        return False
    path = SCHEMA_DIR / "chips.json"
    key = f"{board.get('platform', '')}/{board.get('target', '')}"
    st = path.stat()
    codecs = _video_decoders(path, st.st_mtime_ns, st.st_size, st.st_ino).get(key, [])
    return isinstance(codecs, list) and "mjpeg" in codecs


def _has_audio_feature(features):
    return any("audio" in FEATURE_CAPABILITIES.get(name, ()) for name in features)


def feature_requirements(name: str, board: dict[str, Any], interaction: dict[str, Any]) -> tuple[list[str], list[str]]:
    """返回已选板卡变体上的实际需求及缺项，供产品解析、配置生成和选配向导共用。"""
    caps = set(board["capabilities"])
    needs = []
    for need in FEATURE_CAPABILITIES[name]:
        if need == VIDEO_PATH:
            if (has_capability(caps, "camera") or interaction.get("profile") == "headless-key"
                    or interaction.get("display_content") == "none"):
                need = "camera"
            elif _can_receive_video(board):
                need = "display"
        needs.append(need)
    return needs, [need for need in needs if need == VIDEO_PATH or not has_capability(caps, need)]


def resolve_product(data: dict[str, Any], board: dict[str, Any], registry: dict[str, Any], *,
                    variant: str | None = None) -> dict[str, Any]:
    """两份清单都通过独立校验后生成装配视图，不改写输入。"""
    board = board_registry.select_variant(board, variant)
    tier = board.get("tier")
    if not isinstance(tier, str) or tier not in TIER_ORDER:
        raise ValueError("P3 板清单必须声明 T1、T2 或 T3")
    caps = set(board["capabilities"])
    features = []
    for name in data["required_features"] + data["optional_features"]:
        _, missing = feature_requirements(name, board, data["interaction"])
        if not missing:
            features.append(name)
        elif name in data["required_features"]:
            detail = "、".join("camera 或支持 MJPEG 下行解码的彩屏" if c == VIDEO_PATH else c for c in missing)
            raise ValueError(f"P4 功能 {name} 需要板子具备：{detail}")

    policy = product_policy.normalize(data)
    policy_ui = policy.pop("interaction")
    # The first-use catalog probes capabilities without a complete manifest.
    # validate_product still requires an explicit version on disk.
    legacy = data.get("schema_version", 2) == 2
    ui = dict(data["interaction"] if legacy else policy_ui)
    display = board.get("peripherals", {}).get("display", {})
    board_registry.validate_display(display)
    # Legacy profiles are preferences. Explicit content requirements precede fallback.
    content = ui.get("display_content")
    capable = display.get("full_ui_capable")
    if not legacy:
        ui.setdefault("profile", "headless-key" if content == "none" else
                      "touch-full" if content == "full" or ("touch" in caps and capable is True) else "display-key")
        if ui.get("layout", "auto") == "auto":
            ui["layout"] = "large"
        if "display" in caps and ui["profile"] != "headless-key" and ui["layout"] == "none":
            raise ValueError("P5 有屏交互档不能使用 interaction.layout=none")
    if content == "full":
        if ui["layout"] == "none":
            raise ValueError("P5 interaction.display_content=full 不能使用 layout=none")
        if capable is not True or not {"display", "touch"} <= caps or ui["profile"] != "touch-full":
            raise ValueError("P5 interaction.display_content=full 需要 display、full_ui_capable=true、touch 和 touch-full")
    elif content is None and ui["profile"] == "touch-full" and capable is False:
        raise ValueError("P5 interaction.profile=touch-full 与 full_ui_capable=false 冲突，请指定轻量显示内容")
    elif content == "none":
        if "display" in caps and ui["profile"] != "headless-key":
            raise ValueError("P5 interaction.display_content=none 需要 headless-key")
    elif content is not None and ("display" not in caps or ui["profile"] == "headless-key"):
        raise ValueError(f"P5 interaction.display_content={content} 需要显示屏和有屏交互档")
    if "display" not in caps or ui["profile"] == "headless-key":
        ui.update(profile="headless-key", layout="none")
    else:
        if ui["profile"] == "touch-full" and "touch" not in caps:
            ui["profile"] = "display-key"
        large_enough = all(type(display.get(axis)) is int and display[axis] >= LARGE_MIN_EDGE
                           for axis in ("width", "height"))
        if ui["layout"] == "large" and (display.get("kind") == "text-oled" or not large_enough):
            ui["layout"] = "compact"
    for field, table in (("profile", "profiles"), ("layout", "layouts")):
        choice = registry.get(table, {}).get(ui[field])
        if choice is None or not set(choice.get("required_capabilities", [])) <= caps:
            raise ValueError(f"P5 板子不支持 {field} {ui[field]}")
    has_keys = "buttons" in caps
    if "keys" in board:
        has_keys = any(key["software_readable"] for key in board["keys"])
    # Only touch-full retains the touch input in the assembled product.
    has_touch = ui["profile"] == "touch-full" and "touch" in caps
    voice = policy_ui["voice"]
    needs_voice = not has_touch and not has_keys and voice["force_wake_headless"]
    ui.setdefault("voice_control", voice.get("enabled", (legacy and "display" not in caps) or needs_voice))
    voice["enabled"] = ui["voice_control"]
    if "wake_words" in voice.get("local", {}) and (not voice["enabled"] or not _has_audio_feature(features)):
        raise ValueError("P5 interaction.voice.local.wake_words 需要启用语音且具备 audio 功能")
    if needs_voice and not ui["voice_control"]:
        raise ValueError("P5 无触摸无按键时必须启用 voice_control")
    if ui["voice_control"] and "audio" not in caps:
        raise ValueError("P5 启用 voice_control 需要板子具备 audio")
    plugins = []
    for name in data.get("plugins", []):
        rule = PLUGIN_RULES[name]
        if TIER_ORDER[tier] >= TIER_ORDER[rule["min_tier"]] and set(rule["capabilities"]) <= caps:
            plugins.append(name)
    # Keep the compact v2 interaction view and resolved layout used by build clients.
    policy_ui.update(ui)
    if legacy:
        policy["arbitration"].update(data.get("arbitration", {}))
    elif ui["layout"] != "none" and data["interaction"].get("layout", "auto") == "auto":
        policy_ui["layout"] = "auto"
    policy_ui.setdefault("display_content", {"headless-key": "none", "display-key": "status",
                                             "touch-full": "full"}[ui["profile"]])
    supplied = data.get("branding", {}).get("network_defaults", {})
    return {**data, **policy, "tier": tier, "features": features, "plugins": plugins, "interaction": ui,
            "ap_guide_prompt": data.get("ap_guide_prompt", ""),
            "interaction_policy": policy_ui, "network_fields": tuple(supplied),
            "has_ring_timeout_s": "ring_timeout_s" in data.get("arbitration" if legacy else "call_policy", {}),
            "has_headless_min_volume_pct": "headless_min_volume_pct" in data.get("binding", {})}
