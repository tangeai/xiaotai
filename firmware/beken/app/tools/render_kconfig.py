#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Render board-specific BK7258 AP/CP Kconfig and manage build state hygiene.

Drives every hardware-dependent Kconfig symbol strictly from board.json
(sdk_managed + peripherals), never from board IDs or product names. Always
enforces CONFIG_BSSID_CONNECT=y in the CP configuration for net/beken Wi-Fi
security policy alignment, validates --variant against board.json, and detects
board/config switches to invalidate stale output/generated directories.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import sys
from pathlib import Path

STALE_OUT_ARTIFACTS = (
    "all-app.bin",
    "app_pack.rbl",
    "ap.elf",
    "cp.elf",
    "ap.bin",
    "cp.bin",
    "ap.map",
    "cp.map",
    "ap.sdkconfig",
    "cp.sdkconfig",
)
SIG_FILE = ".xiaotai_build_sig"


def set_kconfig(text: str, key: str, value: str | None) -> str:
    """Set or unset a single CONFIG_* key in a Kconfig file."""
    replacement = f"# {key} is not set" if value is None else f"{key}={value}"
    pattern = re.compile(rf"^(?:# )?{re.escape(key)}(?:=.*| is not set)$", re.MULTILINE)
    if pattern.search(text):
        return pattern.sub(replacement, text, count=1)
    if not text.endswith("\n"):
        text += "\n"
    return text + replacement + "\n"


def validate_variant(board_path: Path, variant: str) -> None:
    """Validate that variant is declared in the board manifest's variants list."""
    board = json.loads(board_path.read_text(encoding="utf-8"))
    raw_variants = board.get("variants")
    allowed: list[str] = []
    if isinstance(raw_variants, list):
        for item in raw_variants:
            if isinstance(item, dict) and isinstance(item.get("name"), str) and item["name"]:
                allowed.append(item["name"])
    if not allowed:
        allowed = ["default"]
    if variant not in allowed:
        board_id = board.get("id", str(board_path))
        raise ValueError(
            f"unsupported --variant '{variant}' for board '{board_id}' "
            f"(allowed: {', '.join(allowed)})"
        )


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
    is_1wire_lcd = is_dual_gc9d01 or is_st7789

    ap["CONFIG_LCD_SPI_ST7789V2"] = "y" if is_st7789 else None
    ap["CONFIG_LCD_SPI_GC9D01"] = "y" if is_dual_gc9d01 else None
    ap["CONFIG_QSPI"] = "y"
    # Single-wire QSPI keeps GPIO5 (LCD DC) and GPIO7 (button) free on 1-wire SPI LCD boards.
    ap["CONFIG_QSPI_LINE_MODE"] = "1" if is_1wire_lcd else "4"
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
    with path.open("w", encoding="utf-8", newline="\n") as fh:
        fh.write(content)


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


def compute_build_signature(
    board_path: Path,
    product_path: Path,
    variant: str,
    ap_cfg: Path | None = None,
    cp_cfg: Path | None = None,
    discovery_url: str = "",
) -> str:
    playout = os.environ.get("XIAOTAI_DEVICE_PLAYOUT", "0")
    if playout not in ("0", "1"):
        raise ValueError("XIAOTAI_DEVICE_PLAYOUT must be 0 or 1")
    h = hashlib.sha256()
    for label, payload in (
        ("board", board_path.read_bytes()),
        ("product", product_path.read_bytes()),
        ("device_playout", playout.encode("ascii")),
        ("variant", variant.encode("utf-8")),
        ("discovery_url", discovery_url.encode("utf-8")),
    ):
        h.update(label.encode("ascii") + b"\0" + payload + b"\0")
    if ap_cfg is not None and ap_cfg.is_file():
        h.update(b"ap_cfg\0" + ap_cfg.read_bytes() + b"\0")
    if cp_cfg is not None and cp_cfg.is_file():
        h.update(b"cp_cfg\0" + cp_cfg.read_bytes() + b"\0")
    return h.hexdigest()


def is_stale_dir(target_dir: Path, expected_sig: str) -> bool:
    """Return True if target_dir holds build/generated state that does not match expected_sig."""
    if not target_dir.exists():
        return False
    sig_path = target_dir / SIG_FILE
    if sig_path.is_file() and sig_path.read_text(encoding="utf-8").strip() == expected_sig:
        return False
    return any(target_dir.iterdir())


def clean_stale_out(out_dir: Path, expected_sig: str) -> bool:
    """Remove stale .build directory and firmware artifacts when switching boards/configs."""
    if not is_stale_dir(out_dir, expected_sig):
        return False
    build_sub = out_dir / ".build"
    if build_sub.exists():
        shutil.rmtree(build_sub)
    for name in STALE_OUT_ARTIFACTS:
        p = out_dir / name
        if p.exists():
            p.unlink()
    sig_path = out_dir / SIG_FILE
    if sig_path.exists():
        sig_path.unlink()
    return True


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", type=Path, required=True)
    parser.add_argument("--base-ap", type=Path)
    parser.add_argument("--base-cp", type=Path)
    parser.add_argument("--out-ap", type=Path)
    parser.add_argument("--out-cp", type=Path)
    parser.add_argument("--validate-variant", dest="variant")
    parser.add_argument("--product", type=Path)
    parser.add_argument("--discovery-url", default="")
    parser.add_argument("--print-sig", action="store_true")
    parser.add_argument("--clean-stale-out", type=Path)
    args = parser.parse_args(argv)

    if args.variant is not None:
        try:
            validate_variant(args.board, args.variant)
        except ValueError as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 2

    if args.base_ap and args.base_cp and args.out_ap and args.out_cp:
        render(args.board, args.base_ap, args.base_cp, args.out_ap, args.out_cp)

    if args.print_sig or args.clean_stale_out:
        if not args.product or args.variant is None:
            print("error: --product and --validate-variant are required for signature operations", file=sys.stderr)
            return 2
        sig = compute_build_signature(
            args.board,
            args.product,
            args.variant,
            ap_cfg=args.out_ap,
            cp_cfg=args.out_cp,
            discovery_url=args.discovery_url,
        )
        if args.clean_stale_out:
            cleaned = clean_stale_out(args.clean_stale_out, sig)
            print("cleaned" if cleaned else "fresh")
        if args.print_sig:
            print(sig)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
