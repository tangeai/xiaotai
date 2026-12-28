# SPDX-License-Identifier: MIT
"""Beken SDK-managed wiring."""

import json

from .. import board_codegen
from ..firmware_version import BK7258_BASELINES
from ._common import RESOURCE_KEYS, SCHEMA_DIR, PlatformConfig, WiringError, button_capacity, gpio_fields


def managed_values(board, quote):
    """Keep SDK capacity facts separate from IDF DMA/partition estimates."""
    for key in RESOURCE_KEYS:
        capacity = board["resources"].get(key)
        yield "BOARD_" + key.upper(), str(capacity if capacity is not None else -1)
    display = board["peripherals"].get("display", {})
    for axis in ("width", "height"):
        yield "SCREEN_" + axis.upper(), str(display.get(axis, 0))
    baseline = BK7258_BASELINES.get(board["id"].removesuffix("-v3"))
    if baseline:
        version, build = baseline
        yield "MIGRATION_VERSION", quote(version)
        yield "MIGRATION_BUILD", f"{build}u"


def render_config(board, quote):
    return PlatformConfig(
        files={"xiaotai_board_gen.c": board_codegen.render(board, quote),
               "xiaotai_sdk_managed.h": board_codegen.managed_header(board, quote)},
        board_cmake=["set(XIAOTAI_GENERATED_BOARD ON)", "set(XIAOTAI_SDK_MANAGED ON)"],
        header_values=list(managed_values(board, quote)),
    )


def validate_drivers(board):
    """Cross-check SDK routing against the approved chip and device catalogs."""
    if board.get("schema_version") != 2:
        raise WiringError("/schema_version", "SDK-managed wiring requires schema 2")

    def require(condition, path, message):
        if not condition:
            raise WiringError(path, f"{path}: {message}")

    def load(name):
        path = SCHEMA_DIR / (name + ".json")
        return json.loads(path.read_text(encoding="utf-8"))

    chip = load("chips")["sdk_managed"]["bk7258"]
    devices = load("devices")["sdk_managed"]["bk7258"]
    definitions = load("board.schema")["$defs"]
    sections = definitions["bk7258_managed"]["properties"]

    def fields(node, spec, path):
        # Code generation runs without jsonschema. Only emit keys from the
        # selected closed schema object, including nested amplifier and eye pins.
        properties = spec["properties"]
        require(isinstance(node, dict) and set(spec["required"]) <= node.keys() <= properties.keys(),
                path, "missing or unknown SDK fields")
        for key, dependencies in spec.get("dependentRequired", {}).items():
            if key in node:
                for dependency in dependencies:
                    require(dependency in node, path + "/" + dependency, f"required with {key}")
        for key, value in node.items():
            rule = properties[key]
            if "$ref" in rule:
                rule = definitions[rule["$ref"].split("/")[-1]]
            if "const" in rule:
                require(value == rule["const"], path + "/" + key, f"expected {rule['const']}")
            elif rule.get("type") == "boolean":
                require(type(value) is bool, path + "/" + key, "expected boolean")
            elif rule.get("type") == "integer":
                require(type(value) is int and rule["minimum"] <= value <= rule.get("maximum", value),
                        path + "/" + key, "invalid integer")

    require(board["target"] == "bk7258" and board["sdk"]["name"] == chip["sdk"],
            "/sdk/name", "expected bk7258 and bk_avdk_smp")
    require("wiring" not in board, "/wiring", "cannot mix wiring and sdk_managed")
    sdk = board.get("sdk_managed")
    parts = board["peripherals"]
    caps = set(board["capabilities"])
    require({"audio", "buttons", "wifi"} <= caps, "/capabilities", "expected audio, buttons and wifi")
    unsupported = caps - {"aec", "audio", "buttons", "camera-h264", "display", "touch", "wifi"}
    require(not unsupported, "/capabilities", f"unsupported BK7258 capabilities: {sorted(unsupported)}")
    expected = {"audio", "network", "buttons"}
    for role, cap in (("display", "display"), ("touch", "touch"), ("camera", "camera-h264")):
        if cap in caps:
            expected.add(role)
    require(isinstance(sdk, dict) and expected <= sdk.keys() <= expected | {"indicators"},
            "/sdk_managed", "devices must match board capabilities")
    for role in sorted(sdk.keys() - {"buttons", "display"}):
        fields(sdk[role], sections[role], "/sdk_managed/" + role)
    audio = sdk["audio"]
    require(audio.get("input") == devices["audio"]["input"] and audio.get("output") == devices["audio"]["output"]
            and isinstance(audio.get("amp"), dict) and audio["amp"].get("kind") in devices["audio"]["amp_kinds"]
            and audio.get("aec_reference") in [None, *devices["audio"]["aec_references"]],
            "/sdk_managed/audio", "unsupported audio configuration")
    fields(audio["amp"], definitions["bk7258_amp_" + audio["amp"]["kind"]], "/sdk_managed/audio/amp")
    require(sdk["network"] == devices["network"], "/sdk_managed/network", "expected Wi-Fi")

    buttons = sdk["buttons"]
    require(isinstance(buttons, list) and len(buttons) == parts.get("buttons", {}).get("count"),
            "/peripherals/buttons/count", "count must match sdk_managed.buttons")
    roles = set()
    for i, button in enumerate(buttons):
        path = f"/sdk_managed/buttons/{i}"
        fields(button, sections["buttons"]["items"], path)
        role = button["role"]
        require(role in devices["button_roles"] and role not in roles, path + "/role", "invalid or duplicate role")
        roles.add(role)
    require("main" in roles, "/sdk_managed/buttons", "missing main button")

    if "display" in sdk:
        panel = sdk["display"]
        require(isinstance(panel, dict), "/sdk_managed/display", "expected object")
        driver = panel.get("driver")
        require(driver in devices["displays"], "/sdk_managed/display/driver", "unsupported display")
        fields(panel, definitions["bk7258_" + driver], "/sdk_managed/display")
        dual = driver == "gc9d01_dual_sdk"
        display = parts.get("display", {})

        if dual:
            for side in ("left", "right"):
                fields(panel[side], definitions["bk7258_qspi_eye"], f"/sdk_managed/display/{side}")
            require(panel["left"]["bus"] != panel["right"]["bus"], "/sdk_managed/display/right/bus",
                    "dual panels need distinct QSPI buses")
        for axis in ("width", "height"):
            size = panel.get(("logical_" if dual else "") + axis)
            require(size == display.get(axis),
                    "/peripherals/display/" + axis, "logical size does not match panel geometry")

    camera = sdk.get("camera", {})
    if "camera" in sdk:
        require(camera.get("driver") == devices["cameras"]["driver"], "/sdk_managed/camera/driver", "expected DVP")
        sensors = camera["sensors"]
        require(isinstance(sensors, list) and sensors and all(s in devices["cameras"]["sensors"] for s in sensors)
                and len(set(sensors)) == len(sensors), "/sdk_managed/camera/sensors", "invalid camera sensors")
        for signal, value in chip["fixed_dvp_pins"].items():
            key = signal + ("_pins" if signal == "data" else "_pin")
            require(camera.get(key) == value, "/sdk_managed/camera/" + key, f"fixed DVP routing requires {value}")
    touch = sdk.get("touch", {})
    shared = False
    if "touch" in sdk:
        require(touch.get("driver") in devices["touch"], "/sdk_managed/touch/driver", "unsupported touch")
        bus = touch.get("i2c_bus")
        pins = {key: touch.get(key + "_pin") for key in ("scl", "sda")}
        require(bus in ("i2c0", "i2c1") or isinstance(bus, str) and chip["sim_i2c_buses"].get(bus) == pins,
                "/sdk_managed/touch/i2c_bus", "bus does not match SIM I2C pins")
        shared = bool(camera) and all(camera.get(f"sccb_{k}_pin") == v for k, v in pins.items())
        require(touch.get("shared_with_camera_sccb") is shared, "/sdk_managed/touch/shared_with_camera_sccb",
                "sharing must match camera SCCB routing")

    limits = chip["observed_gpio_range"]
    for path, pin in gpio_fields(sdk, "/sdk_managed"):
        if pin != -1:
            require(type(pin) is int and limits["min"] <= pin <= limits["max"]
                    and pin not in chip["uart0_pins"].values(), path, "invalid GPIO or reserved for UART0")
