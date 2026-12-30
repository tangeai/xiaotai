# SPDX-License-Identifier: MIT
"""BR28 integrated peripherals and board configuration for diagnostic builds."""
import json

from .. import board_codegen
from ._common import ConfigError, PlatformConfig, SCHEMA_DIR, WiringError, button_capacity


def validate_drivers(board):
    """The native generator also runs without a JSON Schema validator."""
    def require(condition, path, message):
        if not condition:
            raise WiringError(path, f"{path}: {message}")

    require(board.get("schema_version") == 2 and board.get("target") == "br28",
            "/target", "expected schema 2 BR28")
    require("wiring" not in board and "coprocessors" not in board,
            "/sdk_managed", "only the integrated SDK routes are supported")
    pins = json.loads((SCHEMA_DIR / "chips.json").read_text(encoding="utf-8"))
    chip = pins["sdk_managed"]["br28"]
    require(board["id"] in chip["documented_boot_pins"], "/id", "no documented boot key")
    pin = json.loads((SCHEMA_DIR.parents[1] / "third_party/byle-sdk.pin").read_text(encoding="utf-8"))
    require(board["sdk"]["name"] == pin["repo"].rsplit("/", 1)[-1].removesuffix(".git")
            and board["sdk"]["version"] == pin["commit"], "/sdk", "expected pinned Byle SDK")
    catalog = json.loads((SCHEMA_DIR / "devices.json").read_text(encoding="utf-8"))
    expected = catalog["sdk_managed"]["br28"]
    actual = board.get("sdk_managed")
    require(isinstance(actual, dict) and actual.keys() == expected.keys(),
            "/sdk_managed", "expected audio, network and buttons")
    for role, fields in expected.items():
        values = actual[role]
        require(isinstance(values, dict) and values.keys() == fields.keys(),
                "/sdk_managed/" + role, "missing or unknown field")
        for key, want in fields.items():
            require(type(values[key]) is type(want) and values[key] == want,
                    f"/sdk_managed/{role}/{key}", f"expected {want}")
    require(set(board["capabilities"]) == {"audio", "aec", "wifi", "buttons"},
            "/capabilities", "expected single-mic audio with reference, Wi-Fi and a button")
    parts = board["peripherals"]
    for name in ("display", "touch", "camera"):
        require(parts.get(name, {}).get("presence", "absent") == "absent",
                "/peripherals/" + name, "not present")
    for name in ("microphone", "speaker", "buttons"):
        require(parts.get(name, {}).get("presence") == "required", "/peripherals/" + name, "required")
    for name, field in (("microphone", "channels"), ("buttons", "count")):
        value = parts[name].get(field)
        require(type(value) is int and value == 1, f"/peripherals/{name}/{field}", "expected one")
    require(board.get("keys") == [{"name": "boot", "role": "system", "software_readable": True, "as": "main"}],
            "/keys", "expected one readable boot key as main")


def render_config(board, quote):
    return PlatformConfig(
        files={"xiaotai_board_gen.c": board_codegen.render(board, quote),
               "xiaotai_sdk_managed.h": board_codegen.managed_header(board, quote)},
        board_cmake=["set(XIAOTAI_GENERATED_BOARD ON)", "set(XIAOTAI_SDK_MANAGED ON)"],
    )


def product_components(product, components):
    """Select logical components only. The boot ELF has its own native source list."""
    features = set(product["features"])
    if features - {"ai_talk", "call", "wechat"} or product["interaction"]["profile"] != "headless-key":
        raise ConfigError("Byle diagnostic configuration requires a headless audio product")
    excluded = {"xiaotai_at", "xiaotai_intercom", "xiaotai_contacts", "xiaotai_desk",
                "xiaotai_bridge", "xiaotai_desk_console"}
    if "ai_talk" not in features:
        excluded.add("xiaotai_ai_chat")
    if not features & {"call", "wechat"}:
        excluded.add("xiaotai_call")
    return [name for name in components if name not in excluded]
