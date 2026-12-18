# SPDX-License-Identifier: MIT
"""Schema 2 wiring: one shared control bus and one instance of each HAL factory."""
from __future__ import annotations

GPIO = {
    "esp32c3": set(range(22)) - set(range(12, 18)),
    "esp32s3": set(range(49)) - set(range(22, 26)),
    "esp32s31": set(range(62)) - {29, 41},
    "esp32p4": set(range(55)),
}
DRIVERS = {
    "display": {"ssd1306", "st7789", "st7796", "co5300"},
    "audio": {"es8311"},
    "buttons": {"button_gpio"},
    "network": {"wifi", "hosted"},
    "camera": {"csi", "dvp"},
}
# Required and optional members. Names map to HAL fields, never free-form C.
FIELDS = {
    "i2c": ("port sda_pin scl_pin hz pullup", ""),
    "i2s": ("i2s_port mclk_pin bclk_pin ws_pin din_pin dout_pin", "mclk_multiple dma_descriptors dma_frames"),
    "spi": ("spi_host sclk_pin mosi_pin hz", ""),
    "sdio": ("clk_pin cmd_pin data_pins reset_pin", ""),
    "qspi": ("spi_host sclk_pin data_pins hz", ""),
    "es8311": ("amp_pin mic_gain_db", "address alternate_address adc_address amp_active_low amp_enable_ms i2c_hz"),
    "button_gpio": ("pin active_low pullup", "debounce_ms"),
    "wifi": ("", ""),
    "hosted": ("", "link_timeout_ms tx_buffers_on_demand"),
    "ssd1306": ("address", "alternate_address mirror_x mirror_y"),
    "lcd": ("cs_pin dc_pin reset_pin backlight_pin transfer_pixels",
            "spi_mode bgr invert swap_xy mirror_x mirror_y backlight_active_low backlight_hz "
            "backlight_timer backlight_channel touch_address touch_reset_pin touch_mirror_x touch_mirror_y touch_swap_xy"),
    "co5300": ("cs_pin reset_pin transfer_pixels", "touch_address touch_hz touch_mirror_x touch_mirror_y touch_swap_xy"),
    "csi": ("sccb_hz sensor_address sensor_id_reg sensor_id fps", "rotation buffers setup"),
    "dvp": ("xclk_pin xclk_hz xclk_timer xclk_channel data_pins vsync_pin href_pin pclk_pin",
            "sensor_id alternate_sensor_id rotation buffers power_settle_ms"),
}
FLAGS = set("pullup active_low mirror_x mirror_y bgr invert swap_xy touch_mirror_x touch_mirror_y "
            "touch_swap_xy amp_active_low backlight_active_low tx_buffers_on_demand".split())
LIMITS = {
    "port": (0, 1), "i2s_port": (0, 1), "spi_host": (1, 2), "spi_mode": (0, 3),
    "mic_gain_db": (0, 30), "rotation": (0, 3), "fps": (1, 255), "buffers": (1, 255),
    "dma_descriptors": (2, 255), "transfer_pixels": (1, 16777216), "link_timeout_ms": (1, 60000),
    "backlight_timer": (0, 3), "backlight_channel": (0, 7), "xclk_timer": (0, 3), "xclk_channel": (0, 7),
}


def require(condition, message):
    if not condition:
        raise ValueError("wiring: " + message)


def validate(board):
    target, wiring = board["target"], board["wiring"]
    caps, parts = set(board["capabilities"]), board["peripherals"]
    require(board["platform"] == "esp-idf" and target in GPIO, "unsupported platform or target")
    require(isinstance(wiring, dict) and {"buses", "devices"} <= wiring.keys() <= {"buses", "devices", "hooks"},
            "expected buses, devices and optional hooks")
    buses, devices = wiring["buses"], wiring["devices"]
    require(isinstance(devices, dict) and {"audio", "display", "network"} <= devices.keys() <= DRIVERS.keys(),
            "expected display, audio, network and optional buttons/camera")
    pins, addresses = set(), set()

    def pin(value, field):
        require(type(value) is int, field + " must be a GPIO number")
        if value == -1 and field in ("amp_pin", "reset_pin", "touch_reset_pin", "backlight_pin"):
            return
        require(value in GPIO[target] and value not in pins, f"invalid or reused GPIO {value}: {field}")
        pins.add(value)

    def fields(kind, values):
        required, optional = (set(s.split()) for s in FIELDS[kind])
        require(isinstance(values, dict) and required <= values.keys() <= required | optional,
                f"missing or unknown fields for {kind}")
        for key, value in values.items():
            if key in FLAGS:
                require(type(value) is bool, key + " must be boolean")
            elif key == "pin" or key.endswith("_pin"):
                pin(value, key)
            elif key == "data_pins":
                require(isinstance(value, list) and len(value) == (8 if kind == "dvp" else 4), "data_pins length")
                for item in value:
                    pin(item, key)
            elif key == "setup":
                require(isinstance(value, list) and value and all(
                    isinstance(row, list) and len(row) == 3 and
                    all(type(v) is int and 0 <= v <= limit for v, limit in zip(row, (65535, 255, 255)))
                    for row in value), "setup requires [register, value, mask] triples")
            elif key.endswith("address"):
                require(type(value) is int and 8 <= value < 120 and value not in addresses, "invalid or reused address")
                addresses.add(value)
            else:
                lo, hi = LIMITS.get(key, (1, 80000000) if key.endswith("hz") else (0, 65535))
                require(type(value) is int and lo <= value <= hi, f"invalid {kind}.{key}")
                if target == "esp32c3" and key in ("port", "i2s_port", "spi_host"):
                    require(value == int(key == "spi_host"), "invalid controller index")

    for role, spec in devices.items():
        require(isinstance(spec, dict) and isinstance(spec.get("driver"), str) and
                spec["driver"] in DRIVERS[role], f"unsupported {role} driver")
        driver = spec["driver"]
        fields("lcd" if driver in ("st7789", "st7796") else driver,
               {k: v for k, v in spec.items() if k != "driver"})
    display, audio = devices["display"], devices["audio"]
    panel = display["driver"]
    expected = {"i2c", "i2s"}
    if target == "esp32p4":
        expected.add("sdio")
    if panel != "ssd1306":
        expected.add("qspi" if panel == "co5300" else "spi")
    require(isinstance(buses, dict) and buses.keys() == expected, "bus set does not match devices")
    for name, spec in buses.items():
        fields(name, spec)
    if "sdio" in buses:
        require(buses["sdio"]["reset_pin"] >= 0, "Hosted requires a reset pin")
    require(panel not in ("co5300", "st7796") or target == {"co5300": "esp32s31", "st7796": "esp32p4"}[panel],
            "panel not supported by chip profile")
    hosted = target == "esp32p4"
    required = {"audio", "display", "wifi-hosted" if hosted else "wifi"}
    require(devices["network"]["driver"] == ("hosted" if hosted else "wifi"), "network/target mismatch")
    if "buttons" in devices:
        required.add("buttons")
        require(parts.get("buttons", {}).get("count") == 1, "expected one main key")
    if "touch_address" in display:
        required.add("touch")
        touch = parts.get("touch", {}).get("part")
        require(touch in (("CST9217", "CST9220", "CST9217/CST9220") if panel == "co5300" else ("FT5x06",)),
                "touch controller mismatch")
    else:
        require(not any(k.startswith("touch_") for k in display), "touch_address required")
    if "camera" in devices:
        driver = devices["camera"]["driver"]
        codec = "h264" if driver == "csi" else "mjpeg"
        require(target == {"csi": "esp32p4", "dvp": "esp32s3"}[driver] and
                parts.get("camera", {}).get("codec") == codec, "camera/target/codec mismatch")
        required.add("camera-" + codec)
    require(caps - {"aec", "usb-cdc"} == required, "capabilities do not match devices")
    require("usb-cdc" not in caps or target == "esp32s31", "USB CDC requires the S31 profile")
    for role, part in (("display", panel.upper()), ("speaker", "ES8311"),
                       ("microphone", "ES7210" if "adc_address" in audio else "ES8311")):
        require(parts.get(role, {}).get("part") == part, role + " part mismatch")
        if role != "display":
            require(parts[role].get("sample_rate_hz") == 16000, "audio requires 16 kHz")
    for role in ("display", "camera"):
        if role in devices:
            size = tuple(parts[role].get(key) for key in ("width", "height"))
            require(all(type(v) is int and 0 < v <= 65535 for v in size), "invalid " + role + " size")
            if role == "display" and panel == "ssd1306":
                require(size in ((128, 32), (128, 64)), "unsupported OLED size")
            if role == "camera" and devices[role]["driver"] == "dvp":
                require(size == (320, 240), "unsupported DVP size")
    require(parts["display"].get("kind") == ("text-oled" if panel == "ssd1306" else "color-lcd"),
            "display kind mismatch")
    if display.get("backlight_pin", -1) >= 0:
        require("backlight_hz" in display, "backlight needs PWM frequency")
    require("alternate_address" not in audio or "address" in audio, "missing primary codec address")
    if "address" not in audio:
        require(24 not in addresses, "default codec address already used")
    hooks = wiring.get("hooks", [])
    require(isinstance(hooks, list) and all(h in ("init", "amp", "camera_power") for h in hooks) and
            len(set(hooks)) == len(hooks), "invalid hooks")
    require("amp" not in hooks or audio["amp_pin"] == -1, "amp hook conflicts with GPIO")
    require("camera_power" not in hooks or devices.get("camera", {}).get("driver") == "dvp", "power needs DVP")
