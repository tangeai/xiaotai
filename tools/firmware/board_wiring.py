# SPDX-License-Identifier: MIT
"""Schema 2 wiring for discrete HAL factories and SDK-managed boards."""
from __future__ import annotations

import json
from pathlib import Path
import re

GPIO = {
    "esp32c3": set(range(22)) - set(range(12, 18)),
    "esp32c6": set(range(24)),
    "esp32s3": set(range(49)) - set(range(22, 26)),
    "esp32s31": set(range(62)) - {29, 41},
    "esp32p4": set(range(55)),
}
SPI_LCD_DRIVERS = {"ili9342c", "st7789", "st7796"}
DRIVERS = {
    "gpio_expander": {"pca9557"},
    "display": {"ssd1306", "co5300"} | SPI_LCD_DRIVERS,
    "audio": {"aw88298", "es8311", "inmp441_max98357a"},
    "buttons": {"button_gpio"},
    "network": {"wifi", "hosted"},
    "camera": {"csi", "dvp"},
}
EXTRA_DRIVERS = {
    "display": {"st7701"},
    "touch": {"gt911"},
    "adc": {"es7210"},
}
ALL_DEVICE_ROLES = set(DRIVERS) | set(EXTRA_DRIVERS)
DSI_MAX_DIM = 1280
DSI_DISPLAY_MAX_BYTES = 1280 * 800 * 2
# Matches hal/drivers/esp-idf/button_gpio.c MAX_BUTTONS (within board.schema.json maxItems=9).
ESP_MAX_BUTTONS = 4
# Exact ESP32-P4 revision/frequency pairs supported by ESP-IDF v6.1.1
# (Kconfig.hw_support ESP32P4_REV_MIN_{100,300,301} + Kconfig.cpu).
P4_REVISION_CPU_MHZ = {100: 360, 300: 400, 301: 400}
SLAVE_VERSION_RE = re.compile(r"^[0-9]+\.[0-9]+\.[0-9]+\Z")
COPROCESSOR_KEY_RE = re.compile(r"^[a-z][a-z0-9_-]*\Z")
COPROCESSOR_TARGET_RE = re.compile(r"^[a-z0-9]+(?:-[a-z0-9]+)*\Z")
# Single-line safe identifier for C/CMake/path-safe coprocessor app_project values.
APP_PROJECT_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*\Z")
ESP_HOSTED_TARGETS = frozenset({
    "esp32", "esp32s2", "esp32s3", "esp32c2", "esp32c3", "esp32c5", "esp32c6", "esp32c61",
})
COPROCESSOR_ROLES = frozenset({"wifi", "ble", "thread", "cellular", "gpio"})
COPROCESSOR_BUSES = frozenset({"sdio", "spi", "spi-hd", "uart", "usb"})
COPROCESSOR_MODES = frozenset({"streaming", "packet"})
COPROCESSOR_STACKS = frozenset({"esp-hosted", "esp-at", "at-modem", "custom-rpc"})
COPROCESSOR_PROVISIONINGS = frozenset({"factory-updater", "partition-ota", "http-ota", "manual"})
# Required and optional members. Names map to HAL fields, never free-form C.
FIELDS = {
    "pca9557": ("address outputs", ""),
    "i2c": ("port sda_pin scl_pin hz pullup", ""),
    "i2s": ("i2s_port mclk_pin bclk_pin ws_pin din_pin dout_pin", "mclk_multiple dma_descriptors dma_frames"),
    "i2s_rx": ("i2s_port bclk_pin ws_pin din_pin", ""),
    "i2s_tx": ("i2s_port bclk_pin ws_pin dout_pin", ""),
    "inmp441_max98357a": ("mic_slot", ""),
    "spi": ("spi_host sclk_pin mosi_pin hz", ""),
    "sdio": ("clk_pin cmd_pin data_pins reset_pin", "reset_active_level slave_version"),
    "qspi": ("spi_host sclk_pin data_pins hz", ""),
    "dsi": ("lanes lane_mbps", "ldo_channel ldo_mv"),
    "p4": ("revision_min cpu_mhz", "partition_layout"),
    "s3": ("partition_layout", ""),
    "aw88298": ("amp_gain_db mic_gain_db", "address i2c_hz"),
    "es8311": ("amp_pin mic_gain_db", "address alternate_address adc_address amp_active_low amp_enable_ms i2c_hz"),
    "es7210": ("addresses tdm_slots mic_slot reference_slot", ""),
    "gt911": ("address", "alternate_address polling reset_pin int_pin"),
    "button_gpio": ("pin active_low pullup", "debounce_ms"),
    "wifi": ("", ""),
    "hosted": ("", "link_timeout_ms tx_buffers_on_demand"),
    "ssd1306": ("address", "alternate_address mirror_x mirror_y"),
    "lcd": ("cs_pin dc_pin reset_pin backlight_pin transfer_pixels",
            "spi_mode bgr invert swap_xy mirror_x mirror_y backlight_active_low backlight_hz backlight_mode "
            "backlight_timer backlight_channel touch_address touch_reset_pin touch_mirror_x touch_mirror_y touch_swap_xy"),
    "st7701": ("pixel_clock_hz format buffers hbp hsync hfp vbp vsync vfp rotation reset_pin backlight_pin",
               "backlight_hz backlight_active_low"),
    "co5300": ("cs_pin reset_pin transfer_pixels",
               "touch_address touch_hz touch_mirror_x touch_mirror_y touch_swap_xy gap_x switch_only init_commands"),
    "csi": ("sccb_hz sensor_address sensor_id_reg sensor_id fps", "rotation buffers setup"),
    "dvp": ("xclk_pin xclk_hz xclk_timer xclk_channel data_pins vsync_pin href_pin pclk_pin",
            "sensor_id alternate_sensor_id rotation buffers power_settle_ms power_pin"),
}
FLAGS = set("pullup active_low mirror_x mirror_y bgr invert swap_xy touch_mirror_x touch_mirror_y "
            "touch_swap_xy amp_active_low backlight_active_low tx_buffers_on_demand polling switch_only".split())
LIMITS = {
    "amp_gain_db": (0, 30),
    "port": (0, 1), "i2s_port": (0, 1), "spi_host": (1, 2), "spi_mode": (0, 3),
    "mic_gain_db": (0, 30), "rotation": (0, 3), "fps": (1, 255), "buffers": (1, 255),
    "dma_descriptors": (2, 255), "transfer_pixels": (1, 16777216), "link_timeout_ms": (1, 60000),
    "backlight_timer": (0, 3), "backlight_channel": (0, 7), "xclk_timer": (0, 3), "xclk_channel": (0, 7),
    "lanes": (1, 2), "lane_mbps": (1, 1500), "ldo_channel": (1, 4), "ldo_mv": (500, 3300),
    "hbp": (1, 65535), "hsync": (1, 65535), "hfp": (1, 65535),
    "vbp": (1, 65535), "vsync": (1, 65535), "vfp": (1, 65535),
    "revision_min": (100, 399), "mic_slot": (0, 3), "reference_slot": (0, 3),
}


def _drivers_for(role):
    return DRIVERS.get(role, set()) | EXTRA_DRIVERS.get(role, set())


class WiringError(ValueError):
    def __init__(self, path, message):
        super().__init__("wiring: " + message)
        self.path = path


def button_capacity(board):
    """Count routed inputs independently of the declared peripheral count."""
    if board.get("platform") == "linux":
        # This route describes only a network coprocessor, never GPIO keys.
        return None
    if "sdk_managed" in board:
        devices = board["sdk_managed"]
    elif "wiring" in board and isinstance(board["wiring"], dict):
        devices = board["wiring"].get("devices")
    else:
        return None
    buttons = devices.get("buttons") if isinstance(devices, dict) else None
    if isinstance(buttons, list):
        return len(buttons)
    return int(isinstance(buttons, dict) and "pin" in buttons)


def _gpio_fields(node, path):
    """Walk signal names, including indexed data buses and lists of keys."""
    if isinstance(node, list):
        for index, child in enumerate(node):
            yield from _gpio_fields(child, f"{path}/{index}")
    elif isinstance(node, dict):
        for key, value in node.items():
            child = f"{path}/{key}"
            if key == "pin" or key.endswith("_pin"):
                yield child, value
            elif key.endswith("_pins") and isinstance(value, list):
                for index, pin in enumerate(value):
                    yield f"{child}/{index}", pin
            else:
                yield from _gpio_fields(value, child)


def validate_routes(board):
    """Check physical routing before dispatching to a platform driver validator."""
    wiring = board.get("wiring", {})
    devices = board.get("sdk_managed", wiring.get("devices") if isinstance(wiring, dict) else None)
    panel = devices.get("display") if isinstance(devices, dict) else None
    if isinstance(panel, dict):
        expected = 2 if panel.get("driver") == "gc9d01_dual_sdk" else 1
        if board["peripherals"].get("display", {}).get("count", 1) != expected:
            raise WiringError("/peripherals/display/count", "peripherals.display.count does not match panel driver")
    _validate_coprocessors(board)
    _validate_gpio_ownership(board)


def _validate_coprocessors(board):
    """Validate optional top-level coprocessors and wiring-level coprocessor references."""
    def require(condition, pointer, message):
        if not condition:
            raise WiringError(pointer, message)

    coprocessors = board.get("coprocessors")
    wiring = board.get("wiring") if isinstance(board.get("wiring"), dict) else None
    buses = wiring.get("buses") if isinstance(wiring, dict) and isinstance(wiring.get("buses"), dict) else None
    devices = wiring.get("devices") if isinstance(wiring, dict) and isinstance(wiring.get("devices"), dict) else None

    if coprocessors is not None:
        require(board.get("schema_version") == 2, "/coprocessors", "coprocessors requires schema_version 2")
        require(isinstance(coprocessors, dict) and bool(coprocessors),
                "/coprocessors", "coprocessors must be a non-empty object")
        has_factory_updater = False
        for key, entry in coprocessors.items():
            prefix = f"/coprocessors/{key}"
            require(isinstance(key, str) and bool(COPROCESSOR_KEY_RE.fullmatch(key)),
                    prefix, f"invalid coprocessor key {key!r}")
            require(isinstance(entry, dict)
                    and {"target", "roles", "transport", "firmware"} <= entry.keys()
                    <= {"target", "module", "flash_bytes", "roles", "transport", "firmware"},
                    prefix, "missing or unknown coprocessor fields")

            target = entry["target"]
            require(isinstance(target, str) and bool(COPROCESSOR_TARGET_RE.fullmatch(target)),
                    prefix + "/target", f"invalid coprocessor target {target!r}")
            if "module" in entry:
                mod = entry["module"]
                require(isinstance(mod, str) and bool(mod.strip()) and "\n" not in mod and "\r" not in mod,
                        prefix + "/module", "coprocessor module must be a non-empty single-line string")
            if "flash_bytes" in entry:
                fb = entry["flash_bytes"]
                require(type(fb) is int and fb >= 1, prefix + "/flash_bytes",
                        "coprocessor flash_bytes must be a positive integer")

            roles = entry["roles"]
            require(isinstance(roles, list) and bool(roles)
                    and all(isinstance(r, str) and r in COPROCESSOR_ROLES for r in roles)
                    and len(set(roles)) == len(roles),
                    prefix + "/roles", "coprocessor roles must be a non-empty list of unique valid roles")

            transport = entry["transport"]
            require(isinstance(transport, dict)
                    and {"bus"} <= transport.keys() <= {"bus", "mode", "clock_khz", "bus_width"},
                    prefix + "/transport", "missing or unknown coprocessor transport fields")
            bus = transport["bus"]
            require(isinstance(bus, str) and bus in COPROCESSOR_BUSES,
                    prefix + "/transport/bus", f"invalid coprocessor transport bus {bus!r}")
            if "mode" in transport:
                require(isinstance(transport["mode"], str) and transport["mode"] in COPROCESSOR_MODES,
                        prefix + "/transport/mode", "invalid coprocessor transport mode")
            if "clock_khz" in transport:
                require(type(transport["clock_khz"]) is int and transport["clock_khz"] >= 1,
                        prefix + "/transport/clock_khz", "invalid coprocessor transport clock_khz")
            if "bus_width" in transport:
                require(type(transport["bus_width"]) is int and transport["bus_width"] in (1, 4),
                        prefix + "/transport/bus_width", "coprocessor bus_width must be 1 or 4")

            firmware = entry["firmware"]
            require(isinstance(firmware, dict)
                    and {"stack", "provisioning"} <= firmware.keys()
                    <= {"stack", "protocol_version", "app_project", "provisioning"},
                    prefix + "/firmware", "missing or unknown coprocessor firmware fields")
            stack = firmware["stack"]
            require(isinstance(stack, str) and stack in COPROCESSOR_STACKS,
                    prefix + "/firmware/stack", f"invalid coprocessor stack {stack!r}")
            provisioning = firmware["provisioning"]
            require(isinstance(provisioning, str) and provisioning in COPROCESSOR_PROVISIONINGS,
                    prefix + "/firmware/provisioning", f"invalid coprocessor provisioning {provisioning!r}")
            if provisioning == "factory-updater":
                has_factory_updater = True
            if stack == "esp-hosted":
                require(target in ESP_HOSTED_TARGETS,
                        prefix + "/target", f"esp-hosted target {target!r} is not an official Espressif target")
                require("protocol_version" in firmware,
                        prefix + "/firmware/protocol_version", "esp-hosted requires firmware.protocol_version")
            if "protocol_version" in firmware:
                ver = firmware["protocol_version"]
                require(isinstance(ver, str) and "\n" not in ver and bool(SLAVE_VERSION_RE.fullmatch(ver)),
                        prefix + "/firmware/protocol_version", "invalid coprocessor protocol_version")
            if "app_project" in firmware:
                proj = firmware["app_project"]
                require(isinstance(proj, str) and bool(APP_PROJECT_RE.fullmatch(proj)) and ".." not in proj,
                        prefix + "/firmware/app_project",
                        "coprocessor app_project must be a safe single-line identifier")

            if buses is not None:
                if bus in ("sdio", "spi"):
                    require(bus in buses, prefix + "/transport/bus",
                            f"coprocessor {key} requires wiring.buses.{bus}")
                elif bus == "spi-hd":
                    require("spi" in buses or "qspi" in buses, prefix + "/transport/bus",
                            f"coprocessor {key} requires wiring.buses.spi or wiring.buses.qspi")

        if buses is not None and isinstance(buses.get("sdio"), dict):
            require("slave_version" not in buses["sdio"], "/wiring/buses/sdio/slave_version",
                    "cannot mix top-level coprocessors with deprecated wiring.buses.sdio.slave_version")
        if wiring is not None and "p4" in wiring and has_factory_updater:
            p4 = wiring.get("p4")
            require(isinstance(p4, dict) and p4.get("partition_layout") == "factory-dual-ota",
                    "/wiring/p4/partition_layout",
                    "factory-updater coprocessor requires wiring.p4.partition_layout = factory-dual-ota")

    if devices is not None and isinstance(devices.get("network"), dict) and "coprocessor" in devices["network"]:
        network = devices["network"]
        ref = network["coprocessor"]
        require(network.get("driver") == "hosted", "/wiring/devices/network/coprocessor",
                "wiring.devices.network.coprocessor requires driver = hosted")
        require(isinstance(ref, str) and bool(COPROCESSOR_KEY_RE.fullmatch(ref)),
                "/wiring/devices/network/coprocessor", f"invalid coprocessor reference {ref!r}")
        require(isinstance(coprocessors, dict) and ref in coprocessors,
                "/wiring/devices/network/coprocessor",
                f"dangling coprocessor reference {ref!r}: not found in top-level coprocessors")


def _validate_gpio_ownership(board):
    """Polarity changes the signal level, never the identity of a GPIO."""
    aliases = {}
    sdk = board.get("sdk_managed")
    if board.get("target") == "bk7258" and isinstance(sdk, dict):
        for role in ("audio/amp", "camera", "display"):
            aliases[f"/sdk_managed/{role}/shared_power_pin"] = "shared_power"
        touch = sdk.get("touch")
        if isinstance(touch, dict) and touch.get("shared_with_camera_sccb") is True:
            for line in ("scl", "sda"):
                aliases[f"/sdk_managed/touch/{line}_pin"] = line
                aliases[f"/sdk_managed/camera/sccb_{line}_pin"] = line

    owners = {}
    for section in ("wiring", "sdk_managed"):
        for path, pin in _gpio_fields(board.get(section), "/" + section):
            if type(pin) not in (int, str) or pin == -1:
                continue
            previous = owners.setdefault(pin, path)
            if aliases.get(previous, previous) != aliases.get(path, path):
                raise WiringError(path, f"{path}: GPIO {pin} already in use by {previous}")
    # C6 SiP-flash packages expose GPIO14 but not GPIO10/11; external-flash
    # packages expose GPIO10/11 but not GPIO14.
    if board.get("target") == "esp32c6" and 14 in owners and (10 in owners or 11 in owners):
        raise WiringError(owners[14], "GPIO14 cannot share an ESP32-C6 package with GPIO10 or GPIO11")


def _validate_bk7258(board):
    """Cross-check SDK routing against the approved chip and device catalogs."""
    def require(condition, path, message):
        if not condition:
            raise WiringError(path, f"{path}: {message}")

    def load(name):
        path = Path(__file__).resolve().parents[2] / "boards/schema" / (name + ".json")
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
    for path, pin in _gpio_fields(sdk, "/sdk_managed"):
        if pin != -1:
            require(type(pin) is int and limits["min"] <= pin <= limits["max"]
                    and pin not in chip["uart0_pins"].values(), path, "invalid GPIO or reserved for UART0")


def _validate_launcher_wifi(source, driver):
    path = "/wiring/launcher_wifi"
    if driver != "wifi":
        raise WiringError(path, "launcher storage requires the Wi-Fi driver")
    if not isinstance(source, dict) or source.keys() != {"partition", "namespace", "keys"}:
        raise WiringError(path, "expected only partition, namespace and keys")
    keys = source["keys"]
    if not isinstance(keys, list) or len(keys) != 2 or keys[0] == keys[1]:
        raise WiringError(path + "/keys", "expected two distinct storage keys")
    for field, name in (("partition", source["partition"]), ("namespace", source["namespace"]),
                        ("keys/0", keys[0]), ("keys/1", keys[1])):
        if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9_]{1,15}", name):
            raise WiringError(f"{path}/{field}", "invalid storage identifier")


def validate(board):
    validate_routes(board)
    validate_drivers(board)


def _validate_linux_route(board):
    # The device tree owns all physical routes. Only the shared logical
    # network reference can be selected here. validate_routes checks its key.
    wiring = board["wiring"]
    devices = wiring.get("devices") if isinstance(wiring, dict) else None
    network = devices.get("network") if isinstance(devices, dict) else None
    if (not isinstance(network, dict) or set(wiring) != {"devices"} or set(devices) != {"network"}
            or set(network) != {"driver", "coprocessor"} or network["driver"] != "hosted"):
        raise WiringError("/wiring", "Linux wiring selects a hosted network coprocessor only")


def validate_drivers(board):
    if board["platform"] == "linux":
        return _validate_linux_route(board)
    if board["platform"] == "beken" and board.get("schema_version") == 2:
        return _validate_bk7258(board)
    validate_contract(board)
    # Capture and playback must still share a single I2S clock.
    devices = board["wiring"]["devices"]
    if devices["audio"]["driver"] == "inmp441_max98357a":
        raise WiringError("/wiring/devices/audio/driver", "split I2S assembly not implemented")
    _validate_codec(board["wiring"]["buses"], devices["audio"])


def _validate_codec(buses, audio):
    def require(condition, message, pointer):
        if not condition:
            raise WiringError(pointer, message)

    require(buses["i2s"].get("mclk_multiple", 256) == 256,
            "codec requires 256fs MCLK", "/wiring/buses/i2s/mclk_multiple")
    speeds = [buses["i2c"]["hz"]]
    if "i2c_probe" in buses:
        speeds.append(buses["i2c_probe"]["bus"]["hz"])
    require(0 < audio.get("i2c_hz", max(speeds)) <= 400000,
            "codec requires at most 400000 Hz", "/wiring/devices/audio/i2c_hz")
    if audio["driver"] == "es8311":
        for key in ("address", "alternate_address"):
            require(key not in audio or audio[key] in (0x18, 0x19),
                    "invalid ES8311 address", "/wiring/devices/audio/" + key)
        require("adc_address" not in audio or 0x40 <= audio["adc_address"] <= 0x43,
                "invalid ES7210 address", "/wiring/devices/audio/adc_address")


def validate_contract(board):
    """Check electrical declarations only. Production callers must use validate()."""
    path = "/wiring"

    def require(condition, message, pointer=None):
        if not condition:
            raise WiringError(pointer or path, message)

    target, wiring = board["target"], board["wiring"]
    resources = board.get("resources")
    flash = resources.get("flash_bytes") if isinstance(resources, dict) else None
    caps, parts = set(board["capabilities"]), board["peripherals"]
    require(board["platform"] == "esp-idf" and target in GPIO, "unsupported platform or target")
    require(isinstance(wiring, dict) and {"buses", "devices"} <= wiring.keys()
            <= {"buses", "devices", "hooks", "p4", "s3", "launcher_wifi"},
            "expected buses, devices and optional hooks/p4/s3/launcher_wifi")
    buses, devices = wiring["buses"], wiring["devices"]
    require(isinstance(buses, dict), "expected buses", "/wiring/buses")
    if "i2c_probe" in buses:
        require(target not in ("esp32c3", "esp32c6"), "probe requires two I2C controllers",
                "/wiring/buses/i2c_probe")
    straps, allowed, reserved = (), {}, []
    if target == "esp32c6" or "i2c_probe" in buses:
        # Direct generation need not have jsonschema installed. Enforce the
        # same exact (board id, pointer, GPIO) match as the strict validator.
        catalog = Path(__file__).resolve().parents[2] / "boards/schema/chips.json"
        chip = json.loads(catalog.read_text(encoding="utf-8"))["chips"][target]
        straps = chip["strapping"]
        allowed = chip.get("documented_straps", {}).get(board.get("id"), {})
        if "i2c_probe" in buses:
            reserved = chip["flash"] + chip["psram"]
            if not isinstance(resources, dict) or resources.get("octal_memory") is not False:
                reserved += chip["octal_memory"]
    if target in ("esp32c3", "esp32c6"):
        require(isinstance(resources, dict), "missing resources", "/resources")
        psram = resources.get("psram_bytes")
        # Xmini-C3 also uses null (unknown); neither chip has external RAM.
        require((target == "esp32c3" and psram is None) or (type(psram) is int and psram == 0),
                "no PSRAM on this target; set psram_bytes to 0", "/resources/psram_bytes")
    if target == "esp32c6":
        require(resources.get("octal_memory", False) is False, "no octal bus", "/resources/octal_memory")
        ram = resources.get("ram_bytes")
        require(type(ram) is int and 0 < ram <= 524288, "invalid internal RAM", "/resources/ram_bytes")
        require(board.get("tier") == "T1", "no external memory: T1 only", "/tier")
        # AEC is a usable pipeline, not just an ES8311 reference channel.
        # This profile has no esp-sr provider; other profiles keep their own.
        require("aec" not in caps, "no AEC provider in this profile", "/capabilities")
    require(isinstance(devices, dict) and {"audio", "network"} <= devices.keys() <= ALL_DEVICE_ROLES,
            "expected audio, network and optional display/touch/adc/buttons/camera/gpio_expander")
    addresses, lines = set(), set()

    def virtual_output(value, field):
        require(isinstance(value, dict) and value.get("expander") == "pca9557" and
                value.keys() <= {"expander", "line", "active_low", "external_pullup"} and
                type(value.get("active_low")) is bool, "invalid expander reference")
        require("gpio_expander" in devices, "missing expander")
        line = value.get("line")
        require(type(line) is int and 0 <= line < 8, "invalid expander line")
        require(line not in lines, "duplicate expander line")
        require(field != "cs_pin" or value["active_low"], "external CS must be active low")
        require(value.get("external_pullup") is True if line == 0 else "external_pullup" not in value,
                "external_pullup required only for open-drain P0")
        lines.add(line)

    def pin(value, field):
        require(type(value) is int, field + " must be a GPIO number")
        if value == -1 and field in ("amp_pin", "reset_pin", "touch_reset_pin", "backlight_pin", "int_pin", "xclk_pin"):
            return
        require(value in GPIO[target], f"invalid GPIO {value}: {field}")
        require(value not in reserved, "GPIO reserved for flash or PSRAM")
        require(value not in straps or allowed.get(path) == value, "undocumented strapping pin")

    def fields(kind, values, prefix):
        nonlocal path
        path = prefix
        required, optional = (set(s.split()) for s in FIELDS[kind])
        require(isinstance(values, dict) and required <= values.keys() <= required | optional,
                f"missing or unknown fields for {kind}")
        # Check primary addresses before alternates regardless of JSON key order.
        for key in sorted(values):
            value = values[key]
            path = prefix + "/" + key
            if key in FLAGS:
                require(type(value) is bool, key + " must be boolean")
            elif key == "power_pin" or (isinstance(value, dict) and
                                        (kind, key) in (("lcd", "cs_pin"), ("es8311", "amp_pin"))):
                virtual_output(value, key)
            elif key == "backlight_mode":
                require(value == "gpio", "invalid backlight mode")
            elif key == "pin" or key.endswith("_pin"):
                pin(value, key)
            elif key == "data_pins":
                require(isinstance(value, list) and len(value) == (8 if kind == "dvp" else 4), "data_pins length")
                for index, item in enumerate(value):
                    path = f"{prefix}/{key}/{index}"
                    pin(item, key)
            elif key == "init_commands":
                require(isinstance(value, list) and 1 <= len(value) <= 256, "expected a panel sequence")
                for index, row in enumerate(value):
                    path = f"{prefix}/{key}/{index}"
                    require(isinstance(row, list) and len(row) == 3 and type(row[0]) is int and 0 <= row[0] <= 255
                            and isinstance(row[1], list) and len(row[1]) <= 255
                            and all(type(b) is int and 0 <= b <= 255 for b in row[1])
                            and type(row[2]) is int and 0 <= row[2] <= 65535, "invalid panel command")
            elif key == "setup":
                require(isinstance(value, list) and value and all(
                    isinstance(row, list) and len(row) == 3 and
                    all(type(v) is int and 0 <= v <= limit for v, limit in zip(row, (65535, 255, 255)))
                    for row in value), "setup requires [register, value, mask] triples")
            elif key == "format" and kind == "st7701":
                require(value == "rgb565", "st7701 requires rgb565 format")
            elif key == "buffers" and kind == "st7701":
                require(type(value) is int and value in (1, 2), "st7701 buffers must be 1 or 2")
            elif key == "rotation" and kind == "st7701":
                require(type(value) is int and value in (0, 90, 180, 270), "st7701 rotation must be 0, 90, 180 or 270")
            elif key == "reset_active_level" and kind == "sdio":
                require(isinstance(value, str) and value in ("high", "low"), "invalid sdio reset_active_level")
            elif key == "slave_version" and kind == "sdio":
                require(isinstance(value, str) and "\n" not in value and bool(SLAVE_VERSION_RE.fullmatch(value)),
                        "invalid sdio slave_version")
            elif key == "cpu_mhz" and kind == "p4":
                require(type(value) is int and value in (360, 400), "invalid p4.cpu_mhz")
            elif key == "partition_layout" and kind == "p4":
                require(isinstance(value, str) and value in ("legacy-dual-ota", "factory-dual-ota"),
                        "invalid p4.partition_layout")
            elif key == "partition_layout" and kind == "s3":
                require(isinstance(value, str) and value == "legacy-dual-ota", "invalid s3.partition_layout")
            elif key == "tdm_slots" and kind == "es7210":
                require(type(value) is int and value == 4, "es7210 requires 4 tdm_slots")
            elif key == "addresses" and kind == "es7210":
                require(isinstance(value, list) and 1 <= len(value) <= 4, "es7210 requires 1..4 addresses")
                seen_adc = set()
                for index, item in enumerate(value):
                    path = f"{prefix}/{key}/{index}"
                    require(type(item) is int and item in (0x40, 0x41, 0x42, 0x43)
                            and item not in seen_adc and item not in addresses,
                            "invalid or reused es7210 address")
                    seen_adc.add(item)
                    addresses.add(item)
            elif kind == "gt911" and key in ("address", "alternate_address"):
                require(type(value) is int and value in (0x5D, 0x14) and value not in addresses,
                        "invalid or reused gt911 address")
                addresses.add(value)
            elif key.endswith("address"):
                require(type(value) is int and 8 <= value < 120 and value not in addresses, "invalid or reused address")
                addresses.add(value)
            else:
                lo, hi = LIMITS.get(key, (1, 80000000) if key.endswith("hz") else (0, 65535))
                require(type(value) is int and lo <= value <= hi, f"invalid {kind}.{key}")
                if target in ("esp32c3", "esp32c6") and key in ("port", "i2s_port", "spi_host"):
                    require(value == int(key == "spi_host"), "invalid controller index")

    for role, spec in devices.items():
        if role == "buttons" and isinstance(spec, list):
            path = "/wiring/devices/buttons"
            require(2 <= len(spec) <= ESP_MAX_BUTTONS,
                    f"buttons array requires 2..{ESP_MAX_BUTTONS} entries", path)
            for index, item in enumerate(spec):
                path = f"/wiring/devices/buttons/{index}/driver"
                require(isinstance(item, dict) and item.get("driver") == "button_gpio",
                        "unsupported buttons driver", path)
                fields("button_gpio", {k: v for k, v in item.items() if k != "driver"},
                       f"/wiring/devices/buttons/{index}")
            continue
        path = f"/wiring/devices/{role}/driver"
        require(isinstance(spec, dict) and isinstance(spec.get("driver"), str) and
                spec["driver"] in _drivers_for(role), f"unsupported {role} driver")
        driver = spec["driver"]
        # Keep wiring-layer network.coprocessor separate from HAL factory FIELDS["hosted"]
        # so boards/schema/devices.json catalog parity stays intact.
        ignored = {"driver", "coprocessor"} if (role == "network" and driver == "hosted") else {"driver"}
        fields("lcd" if driver in SPI_LCD_DRIVERS else driver,
               {k: v for k, v in spec.items() if k not in ignored}, f"/wiring/devices/{role}")

    _validate_coprocessors(board)

    if "p4" in wiring:
        require(target == "esp32p4", "p4 configuration requires esp32p4", "/wiring/p4")
        fields("p4", wiring["p4"], "/wiring/p4")
        p4 = wiring["p4"]
        rev = p4["revision_min"]
        require(rev in P4_REVISION_CPU_MHZ,
                f"esp32p4 revision_min {rev} not supported by ESP-IDF v6.1.1 "
                f"(supported: {sorted(P4_REVISION_CPU_MHZ)})",
                "/wiring/p4/revision_min")
        expected_cpu = P4_REVISION_CPU_MHZ[rev]
        require(p4["cpu_mhz"] == expected_cpu,
                f"esp32p4 revision_min {rev} requires {expected_cpu} MHz in ESP-IDF v6.1.1",
                "/wiring/p4/cpu_mhz")
        if "partition_layout" in p4:
            require(type(flash) is int and flash == 33554432,
                    "p4 partition_layout requires 32 MiB flash", "/resources/flash_bytes")

    if "s3" in wiring:
        require(target == "esp32s3", "s3 configuration requires esp32s3", "/wiring/s3")
        fields("s3", wiring["s3"], "/wiring/s3")
        require(type(flash) is int and flash == 16777216,
                "s3 partition_layout requires 16 MiB flash", "/resources/flash_bytes")

    display, audio = devices.get("display", {}), devices["audio"]
    split = audio["driver"] == "inmp441_max98357a"
    if audio["driver"] == "aw88298":
        require(target == "esp32s3", "aw88298 requires esp32s3", "/wiring/devices/audio/driver")
        require("adc" in devices, "aw88298 requires es7210", "/wiring/devices/adc")
    if split:
        require(target == "esp32s3" and "adc" not in devices,
                "split I2S needs ESP32-S3 without an ADC", "/wiring/devices/audio")
        require(audio["mic_slot"] <= 1, "standard I2S has two slots", "/wiring/devices/audio/mic_slot")
    panel = display.get("driver")
    expected = {"i2c", "i2s"}
    if "i2c_probe" in buses:
        expected.add("i2c_probe")
    coprocessors = board.get("coprocessors")
    if isinstance(coprocessors, dict):
        for co in coprocessors.values():
            co_bus = co["transport"]["bus"]
            if co_bus in ("sdio", "spi"):
                expected.add(co_bus)
            elif co_bus == "spi-hd":
                expected.add("qspi" if "qspi" in buses else "spi")
    if devices["network"]["driver"] == "hosted":
        has_hosted_co = (
            "coprocessor" in devices["network"]
            or (isinstance(coprocessors, dict)
                and any(co["firmware"]["stack"] == "esp-hosted" for co in coprocessors.values()))
        )
        if not has_hosted_co:
            expected.add("sdio")
    if panel == "st7701":
        expected.add("dsi")
    elif panel and panel != "ssd1306":
        expected.add("qspi" if panel == "co5300" else "spi")
    for bus in sorted(expected ^ buses.keys()):
        raise WiringError("/wiring/buses/" + bus, "bus set does not match devices")
    for name, spec in buses.items():
        if name == "i2c_probe":
            continue
        if name == "i2s" and split:
            require(isinstance(spec, dict) and spec.keys() == {"rx", "tx"},
                    "expected separate RX and TX", "/wiring/buses/i2s")
            for direction in ("rx", "tx"):
                fields("i2s_" + direction, spec[direction], "/wiring/buses/i2s/" + direction)
            require(spec["rx"]["i2s_port"] != spec["tx"]["i2s_port"],
                    "independent clocks require distinct ports", "/wiring/buses/i2s/tx/i2s_port")
            continue
        fields(name, spec, "/wiring/buses/" + name)
    if "i2c_probe" in buses:
        probe = buses["i2c_probe"]
        prefix = "/wiring/buses/i2c_probe"
        require(isinstance(probe, dict) and {"bus", "addresses"} <= probe.keys()
                <= {"bus", "addresses", "swap_qspi_clock_reset"}, "invalid I2C probe fields", prefix)
        fields("i2c", probe["bus"], prefix + "/bus")
        require(probe["bus"]["port"] != buses["i2c"]["port"],
                "probe requires a separate controller", prefix + "/bus/port")
        targets = probe["addresses"]
        require(isinstance(targets, list) and targets, "expected probe addresses", prefix + "/addresses")
        seen = set()
        for index, address in enumerate(targets):
            require(type(address) is int and 8 <= address < 120 and address not in seen,
                    "invalid or duplicate probe address", f"{prefix}/addresses/{index}")
            seen.add(address)
        if "swap_qspi_clock_reset" in probe:
            require(probe["swap_qspi_clock_reset"] is True and panel == "co5300" and display["reset_pin"] >= 0,
                    "swap requires a QSPI display with reset wired", prefix + "/swap_qspi_clock_reset")
    if "sdio" in buses:
        require(buses["sdio"]["reset_pin"] >= 0, "Hosted requires a reset pin", "/wiring/buses/sdio/reset_pin")
    if "dsi" in buses:
        require(target == "esp32p4", "dsi bus requires esp32p4", "/wiring/buses/dsi")
        dsi = buses["dsi"]
        require(("ldo_channel" in dsi) == ("ldo_mv" in dsi),
                "dsi ldo_channel and ldo_mv must be paired", "/wiring/buses/dsi")
    supported = {"co5300": ("esp32s31", "esp32c6"), "st7796": ("esp32p4",), "st7701": ("esp32p4",),
                 "ili9342c": ("esp32s3",)}
    require((panel not in supported or target in supported[panel]) and
            (target != "esp32c6" or panel in (None, "co5300")),
            "panel not supported by chip profile", "/wiring/devices/display/driver")
    hosted = target == "esp32p4"
    required = {"audio", "wifi-hosted" if hosted else "wifi"}
    if panel:
        required.add("display")
    require(devices["network"]["driver"] == ("hosted" if hosted else "wifi"),
            "network/target mismatch", "/wiring/devices/network/driver")
    if "launcher_wifi" in wiring:
        _validate_launcher_wifi(wiring["launcher_wifi"], devices["network"]["driver"])
    if "buttons" in devices:
        required.add("buttons")
        raw_buttons = devices["buttons"]
        btn_count = len(raw_buttons) if isinstance(raw_buttons, list) else 1
        require(parts.get("buttons", {}).get("count") == btn_count,
                "peripherals.buttons.count must match wired buttons", "/peripherals/buttons/count")
        if isinstance(raw_buttons, list):
            keys = board.get("keys")
            require(isinstance(keys, list), "multi-button wiring requires explicit keys", "/keys")
            readable = sum(1 for key in keys if key["software_readable"])
            require(readable == btn_count,
                    f"multi-button wiring ({btn_count}) must match readable keys ({readable})",
                    "/wiring/devices/buttons")
    if "adc" in devices:
        adc = devices["adc"]
        require("adc_address" not in audio,
                "cannot mix devices.adc with audio.adc_address", "/wiring/devices/audio/adc_address")
        require(adc["mic_slot"] != adc["reference_slot"],
                "es7210 mic_slot and reference_slot must differ", "/wiring/devices/adc/reference_slot")
    if "touch" in devices:
        touch_dev = devices["touch"]
        require("touch_address" not in display,
                "cannot mix devices.touch with display.touch_address", "/wiring/devices/display/touch_address")
        require(touch_dev.get("polling", True) is not False,
                "NOT_SUPPORTED: gt911 interrupt mode (polling=false) is not supported by touch_gt911",
                "/wiring/devices/touch/polling")
        require(touch_dev.get("reset_pin", -1) < 0,
                "NOT_SUPPORTED: gt911 reset_pin >= 0 is not supported by touch_gt911",
                "/wiring/devices/touch/reset_pin")
        require(touch_dev.get("int_pin", -1) < 0,
                "NOT_SUPPORTED: gt911 int_pin >= 0 is not supported by touch_gt911",
                "/wiring/devices/touch/int_pin")
        required.add("touch")
        require(parts.get("touch", {}).get("part") == "GT911",
                "touch controller mismatch", "/peripherals/touch/part")
        require(bool(panel), "gt911 touch requires display dimensions", "/wiring/devices/touch")
    elif "touch_address" in display:
        required.add("touch")
        touch = parts.get("touch", {}).get("part")
        require(touch in (("CST9217", "CST9220", "CST9217/CST9220", "CST820") if panel == "co5300" else ("FT5x06",)),
                "touch controller mismatch", "/peripherals/touch/part")
        require(touch != "CST820" or display["touch_address"] == 0x15,
                "CST820 answers at 0x15 only", "/wiring/devices/display/touch_address")
    else:
        require(not any(k.startswith("touch_") for k in display),
                "touch_address required", "/wiring/devices/display/touch_address")
    if "camera" in devices:
        driver = devices["camera"]["driver"]
        codec = "h264" if driver == "csi" else "mjpeg"
        require(target == {"csi": "esp32p4", "dvp": "esp32s3"}[driver],
                "camera/target mismatch", "/wiring/devices/camera/driver")
        require(parts.get("camera", {}).get("codec") == codec,
                "camera/codec mismatch", "/peripherals/camera/codec")
        required.add("camera-" + codec)
    for index, cap in enumerate(board["capabilities"]):
        pointer = f"/capabilities/{index}"
        require(cap in required | {"aec", "usb-cdc"}, "capabilities do not match devices", pointer)
        require(cap != "usb-cdc" or target == "esp32s31", "USB CDC requires the S31 profile", pointer)
    require(required <= caps, "capabilities do not match devices", "/capabilities")
    mic = "ES7210" if ("adc" in devices or "adc_address" in audio) else "ES8311"
    for role, part in (("display", (panel or "").upper()), ("speaker", "MAX98357A" if split else audio["driver"].upper()),
                       ("microphone", "INMP441" if split else mic)):
        if role == "display" and not panel:
            continue
        path = f"/peripherals/{role}/part"
        require(parts.get(role, {}).get("part") == part, role + " part mismatch")
        if role != "display":
            path = f"/peripherals/{role}/sample_rate_hz"
            require(parts[role].get("sample_rate_hz") == 16000, "audio requires 16 kHz")
    for role in ("display", "camera"):
        if role in devices:
            for axis in ("width", "height"):
                path = f"/peripherals/{role}/{axis}"
                value = parts.get(role, {}).get(axis)
                require(type(value) is int and 0 < value <= 65535, "invalid " + role + " size")
                if role == "display" and panel == "ssd1306":
                    require(value in ((128,) if axis == "width" else (32, 64)), "unsupported OLED size")
                if role == "camera" and devices[role]["driver"] == "dvp":
                    require(value == (320 if axis == "width" else 240), "unsupported DVP size")
    if panel == "ili9342c":
        width, height = (240, 320) if display.get("swap_xy") else (320, 240)
        for field, extent in (("width", width), ("height", height)):
            require(parts["display"][field] == extent, f"ili9342c requires {field}={extent}",
                    "/peripherals/display/" + field)
        require(parts["display"].get("color_bits", 16) == 16, "ili9342c requires RGB565",
                "/peripherals/display/color_bits")
        require(display["transfer_pixels"] >= width, "ili9342c transfer must fit a row",
                "/wiring/devices/display/transfer_pixels")
    if panel == "st7701":
        disp_w, disp_h = parts["display"]["width"], parts["display"]["height"]
        rotated = display["rotation"] in (90, 270)
        native_w, native_h = (disp_h, disp_w) if rotated else (disp_w, disp_h)
        nw_ptr = "/peripherals/display/height" if rotated else "/peripherals/display/width"
        nh_ptr = "/peripherals/display/width" if rotated else "/peripherals/display/height"
        require(native_w <= DSI_MAX_DIM, f"st7701 native width {native_w} exceeds {DSI_MAX_DIM}", nw_ptr)
        require(native_h <= DSI_MAX_DIM, f"st7701 native height {native_h} exceeds {DSI_MAX_DIM}", nh_ptr)
        require(native_w * native_h * 2 <= DSI_DISPLAY_MAX_BYTES,
                "st7701 framebuffer exceeds DSI limit", "/peripherals/display/width")
        if "color_bits" in parts["display"]:
            require(parts["display"]["color_bits"] == 16,
                    "st7701 rgb565 requires 16 color_bits", "/peripherals/display/color_bits")
    if "touch" in devices:
        disp_w, disp_h = parts["display"]["width"], parts["display"]["height"]
        require(disp_w >= 2, "gt911 touch requires display width >= 2", "/peripherals/display/width")
        require(disp_h >= 2, "gt911 touch requires display height >= 2", "/peripherals/display/height")
    require(not panel or parts["display"].get("kind") == ("text-oled" if panel == "ssd1306" else "color-lcd"),
            "display kind mismatch", "/peripherals/display/kind")
    if panel == "co5300":
        width, height = parts["display"]["width"], parts["display"]["height"]
        gap = display.get("gap_x", 0)
        for axis in ("width", "height"):
            require(parts["display"][axis] % 2 == 0, "expected even panel extent", "/peripherals/display/" + axis)
        require(gap % 2 == 0 and gap + width <= 65536, "invalid column offset", "/wiring/devices/display/gap_x")
        require(2 <= display["transfer_pixels"] // width <= 65535,
                "invalid row budget", "/wiring/devices/display/transfer_pixels")
        require(not display.get("touch_swap_xy") or width == height,
                "cannot transpose rectangular touch", "/wiring/devices/display/touch_swap_xy")
    if display.get("backlight_pin", -1) >= 0:
        require("backlight_mode" in display or "backlight_hz" in display,
                "backlight needs PWM frequency", "/wiring/devices/display/backlight_hz")
    elif panel == "st7701":
        require("backlight_hz" not in display,
                "st7701 backlight_hz requires connected backlight_pin", "/wiring/devices/display/backlight_hz")
    if "backlight_mode" in display:
        require(display["backlight_pin"] >= 0 and "backlight_active_low" in display,
                "digital backlight needs GPIO and polarity", "/wiring/devices/display/backlight_pin")
        require(not {"backlight_hz", "backlight_timer", "backlight_channel"} & display.keys(),
                "digital backlight conflicts with PWM fields", "/wiring/devices/display/backlight_mode")
    require("alternate_address" not in audio or "address" in audio,
            "missing primary codec address", "/wiring/devices/audio/address")
    if not split and "address" not in audio:
        default_address = 0x36 if audio["driver"] == "aw88298" else 0x18
        require(default_address not in addresses, "default codec address already used", "/wiring/devices/audio/address")
    hooks = wiring.get("hooks", [])
    if "gpio_expander" in devices:
        chip = devices["gpio_expander"]
        path = "/wiring/devices/gpio_expander"
        require(target == "esp32s3", "no expander profile on target", path + "/driver")
        require(0x18 <= chip["address"] <= 0x1f, "invalid PCA9557 address", path + "/address")
        require(buses["i2c"]["hz"] <= 400000, "PCA9557 requires at most 400000 Hz", "/wiring/buses/i2c/hz")
        if "i2c_probe" in buses:
            require(buses["i2c_probe"]["bus"]["hz"] <= 400000,
                    "PCA9557 requires at most 400000 Hz", "/wiring/buses/i2c_probe/bus/hz")
        require(lines and chip["outputs"] == sum(1 << n for n in lines),
                "expander outputs must match owned lines", path + "/outputs")
        require(not hooks, "expander conflicts with hooks", "/wiring/hooks")
        require(not isinstance(audio.get("amp_pin"), dict) or "amp_active_low" not in audio,
                "duplicate amplifier polarity", "/wiring/devices/audio/amp_active_low")
    require(isinstance(hooks, list) and all(h in ("init", "amp", "camera_power", "backlight") for h in hooks) and
            len(set(hooks)) == len(hooks), "invalid hooks", "/wiring/hooks")
    if "backlight" in hooks:
        require(panel in SPI_LCD_DRIVERS, "backlight hook requires SPI LCD", f"/wiring/hooks/{hooks.index('backlight')}")
        require(display["backlight_pin"] == -1, "backlight hook conflicts with GPIO", "/wiring/devices/display/backlight_pin")
        for key in display:
            require(not key.startswith("backlight_") or key == "backlight_pin",
                    "backlight hook conflicts with GPIO/PWM settings", "/wiring/devices/display/" + key)
    require("amp" not in hooks or audio.get("amp_pin") == -1, "amp hook conflicts with GPIO", "/wiring/devices/audio/amp_pin")
    if "camera_power" in hooks:
        require(devices.get("camera", {}).get("driver") == "dvp", "power needs DVP",
                f"/wiring/hooks/{hooks.index('camera_power')}")
