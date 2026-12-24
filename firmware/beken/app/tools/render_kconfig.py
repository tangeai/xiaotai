#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Render board-specific BK7258 AP and CP Kconfig files from a v2 board.json.

Drives every hardware-dependent Kconfig symbol strictly from board.json
(sdk_managed + peripherals), never from board IDs or product names. Always
enforces CONFIG_BSSID_CONNECT=y in the CP configuration for net/beken Wi-Fi
security policy alignment.
"""
from __future__ import annotations

import argparse
import json
import re
from pathlib import Path


def set_kconfig(text: str, key: str, value: str | None) -> str:
    """Set or unset a single CONFIG_* key in a Kconfig file."""
    replacement = f"# {key} is not set" if value is None else f"{key}={value}"
    pattern = re.compile(rf"^(?:# )?{re.escape(key)}(?:=.*| is not set)$", re.MULTILINE)
    if pattern.search(text):
        return pattern.sub(replacement, text, count=1)
    if not text.endswith("\n"):
        text += "\n"
    return text + replacement + "\n"


def compute_overrides(board: dict) -> tuple[dict[str, str | None], dict[str, str | None]]:
    sdk = board.get("sdk_managed", {})
    ap: dict[str, str | None] = {
        "CONFIG_BSSID_CONNECT": "y",
        "CONFIG_PWM": "y",
        "CONFIG_PSA_MBEDTLS": "y",
        "CONFIG_EASY_FLASH": "y",
        "CONFIG_EASY_FLASH_V4": "y",
        # Touch is driven by L6 hal/drivers/ft6336 over port/beken I2C, not SDK TP.
        "CONFIG_TP": None,
        "CONFIG_TP_FT6336": None,
    }
    cp: dict[str, str | None] = {
        # Mandatory for net/beken/wifi_driver.c BSSID-pinned WPA2/WPA3 join.
        "CONFIG_BSSID_CONNECT": "y",
    }

    display = sdk.get("display", {})
    driver = display.get("driver", "")
    is_dual_gc9d01 = driver == "gc9d01_dual_sdk"
    is_st7789 = driver == "st7789_spi"

    ap["CONFIG_LCD_SPI_ST7789V2"] = "y" if is_st7789 else None
    ap["CONFIG_LCD_SPI_GC9D01"] = "y" if is_dual_gc9d01 else None
    ap["CONFIG_QSPI"] = "y"
    ap["CONFIG_QSPI_LINE_MODE"] = "1" if is_dual_gc9d01 else "4"
    cp["CONFIG_QSPI"] = "y" if is_dual_gc9d01 else None
    cp["CONFIG_QSPI_LINE_MODE"] = "1" if is_dual_gc9d01 else "4"

    ldo_pin = display.get("shared_power_pin")
    if ldo_pin is None:
        ldo_pin = display.get("power_pin")
    if isinstance(ldo_pin, int) and ldo_pin >= 0:
        ap["CONFIG_LDO3V3_CTRL_GPIO"] = str(ldo_pin)
        cp["CONFIG_LDO3V3_CTRL_GPIO"] = str(ldo_pin)

    camera = sdk.get("camera")
    if isinstance(camera, dict):
        ap["CONFIG_DVP_CAMERA"] = "y"
        power_pin = camera.get("power_pin", -1)
        if isinstance(power_pin, int) and power_pin >= 0:
            ap["CONFIG_DVP_CTRL_POWER_GPIO_ID"] = str(power_pin)
        sensors = {s.upper() for s in camera.get("sensors", []) if isinstance(s, str)}
        ap["CONFIG_DVP_GC0308"] = "y" if "GC0308" in sensors else None
        ap["CONFIG_DVP_GC2145"] = "y" if "GC2145" in sensors else None
    else:
        ap["CONFIG_DVP_CAMERA"] = None
        ap["CONFIG_DVP_GC0308"] = None
        ap["CONFIG_DVP_GC2145"] = None

    return ap, cp


def _write_if_changed(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists() and path.read_text(encoding="utf-8") == content:
        return
    path.write_text(content, encoding="utf-8", newline="\n")


def render(board_path: Path, base_ap: Path, base_cp: Path, out_ap: Path, out_cp: Path) -> None:
    board = json.loads(board_path.read_text(encoding="utf-8"))
    ap_overrides, cp_overrides = compute_overrides(board)

    ap_text = base_ap.read_text(encoding="utf-8").replace("\r\n", "\n")
    for key, value in ap_overrides.items():
        ap_text = set_kconfig(ap_text, key, value)
    _write_if_changed(out_ap, ap_text)

    cp_text = base_cp.read_text(encoding="utf-8").replace("\r\n", "\n")
    for key, value in cp_overrides.items():
        cp_text = set_kconfig(cp_text, key, value)
    _write_if_changed(out_cp, cp_text)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", type=Path, required=True)
    parser.add_argument("--base-ap", type=Path, required=True)
    parser.add_argument("--base-cp", type=Path, required=True)
    parser.add_argument("--out-ap", type=Path, required=True)
    parser.add_argument("--out-cp", type=Path, required=True)
    args = parser.parse_args(argv)
    render(args.board, args.base_ap, args.base_cp, args.out_ap, args.out_cp)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
