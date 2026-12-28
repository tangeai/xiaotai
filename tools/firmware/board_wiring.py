# SPDX-License-Identifier: MIT
"""Schema 2 wiring for discrete HAL factories and SDK-managed boards."""
from __future__ import annotations

from .platforms import wiring_plugin
from .platforms._common import WiringError, gpio_fields, validate_coprocessors

# Keep the electrical-only API and catalog names used by generators and tests.
from .platforms.esp_idf import DRIVERS, EXTRA_DRIVERS, FIELDS, GPIO, P4_REVISION_CPU_MHZ, validate_contract


def button_capacity(board):
    """Key checks also run for drafts without a registered wiring provider."""
    plugin = wiring_plugin(board.get("platform"))
    return plugin.button_capacity(board) if plugin is not None else None


def validate_routes(board):
    """Check physical routing before dispatching to a platform driver validator."""
    wiring = board.get("wiring", {})
    devices = board.get("sdk_managed", wiring.get("devices") if isinstance(wiring, dict) else None)
    panel = devices.get("display") if isinstance(devices, dict) else None
    if isinstance(panel, dict):
        expected = 2 if panel.get("driver") == "gc9d01_dual_sdk" else 1
        if board["peripherals"].get("display", {}).get("count", 1) != expected:
            raise WiringError("/peripherals/display/count", "peripherals.display.count does not match panel driver")
    validate_coprocessors(board)
    _validate_gpio_ownership(board)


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
        for path, pin in gpio_fields(board.get(section), "/" + section):
            if type(pin) not in (int, str) or pin == -1:
                continue
            previous = owners.setdefault(pin, path)
            if aliases.get(previous, previous) != aliases.get(path, path):
                raise WiringError(path, f"{path}: GPIO {pin} already in use by {previous}")
    # C6 SiP-flash packages expose GPIO14 but not GPIO10/11; external-flash
    # packages expose GPIO10/11 but not GPIO14.
    if board.get("target") == "esp32c6" and 14 in owners and (10 in owners or 11 in owners):
        raise WiringError(owners[14], "GPIO14 cannot share an ESP32-C6 package with GPIO10 or GPIO11")


def validate(board):
    validate_routes(board)
    validate_drivers(board)


def validate_drivers(board):
    plugin = wiring_plugin(board.get("platform"))
    if plugin is None:
        raise WiringError("/platform", f"unsupported platform: {board.get('platform')}")
    plugin.validate_drivers(board)
