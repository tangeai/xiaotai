# SPDX-License-Identifier: MIT
"""ESP-IDF electrical declarations and assembled driver constraints."""

import json
import re

from ._common import SCHEMA_DIR, SLAVE_VERSION_RE, WiringError, button_capacity, validate_coprocessors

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
    "audio": {"aw88298", "es8311", "es8389", "inmp441_max98357a"},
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
    "es8389": ("amp_pin mic_gain_db", "address"),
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


def validate_drivers(board):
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


def _validate_audio_driver(target, devices, require):
    audio = devices["audio"]
    split = audio["driver"] == "inmp441_max98357a"
    if audio["driver"] == "es8389":
        require(target == "esp32s31" and "adc" not in devices and audio.get("address", 16) == 16
                and audio["mic_gain_db"] == 24 and audio["amp_pin"] >= 0,
                "ES8389 requires S31 stereo, address 0x10, 24 dB and PA GPIO", "/wiring/devices/audio")
    if audio["driver"] == "aw88298":
        require(target == "esp32s3", "aw88298 requires esp32s3", "/wiring/devices/audio/driver")
        require("adc" in devices, "aw88298 requires es7210", "/wiring/devices/adc")
    if split:
        require(target == "esp32s3" and "adc" not in devices,
                "split I2S needs ESP32-S3 without an ADC", "/wiring/devices/audio")
        require(audio["mic_slot"] <= 1, "standard I2S has two slots", "/wiring/devices/audio/mic_slot")
    return split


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
        catalog = SCHEMA_DIR / "chips.json"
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

    validate_coprocessors(board)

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
    split = _validate_audio_driver(target, devices, require)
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
    if audio["driver"] == "es8389":
        mic = "ES8389"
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
        default_address = {"aw88298": 0x36, "es8389": 0x10}.get(audio["driver"], 0x18)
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
    require(isinstance(hooks, list) and all(h in ("init", "amp", "amp_power", "camera_power", "backlight") for h in hooks) and
            len(set(hooks)) == len(hooks), "invalid hooks", "/wiring/hooks")
    require("amp_power" not in hooks or audio["driver"] == "es8389", "unexpected PA rail", "/wiring/hooks")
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
