# SPDX-License-Identifier: MIT
"""The product selects features. The physical board independently supplies needs."""
from __future__ import annotations

from pathlib import Path

import generate_3_0_config as gen
from firmware.board_registry import Board, ManifestError


def validate_profile(physical: dict, chosen: dict) -> None:
    touch = "touch" in physical["capabilities"]
    video = "camera-mjpeg" in physical["capabilities"]
    required = {"ai_talk", "call", "wechat", "room"}
    apps = ["companion", "voice_intercom"]
    if video:
        required.update(("live_view", "video_call"))
        apps.append("recorder")
    arbitration = chosen.get("arbitration", {})
    if (set(chosen["features"]) != required or chosen["applications"] != apps
            or chosen["home"] != apps[0] or chosen["plugins"]
            or chosen["interaction"]["profile"] != ("touch-full" if touch else "display-key")
            or arbitration.get("policy", "phone") != "phone"
            or not 1 <= arbitration.get("ring_timeout_s", 0) <= 2147483
            or chosen["interaction"]["layout"] != "compact" or not chosen["interaction"]["voice_control"]):
        raise ManifestError("terminal board and its installed applications disagree")


def headers(root: Path, board: Board, product: Path) -> dict[str, bytes]:
    physical, chosen = gen.validate(root, board.manifest_path, root / product)
    validate_profile(physical, chosen)
    devices = physical["peripherals"]
    available = []
    for device, needs in (
        ("display", ["DISPLAY"]), ("microphone", ["AUDIO_IN", "PCM_IN"]),
        ("speaker", ["AUDIO_OUT"]), ("touch", ["TOUCH"]), ("buttons", ["KEY"]),
        ("camera", ["CAMERA"]),
    ):
        if devices.get(device, {}).get("presence") == "required":
            available.extend(needs)
    if gen.BoardFacts(physical).network:
        available.append("NETWORK")
    missing = set(gen.product_needs(root, physical, chosen)) - set(available)
    if missing:
        raise ManifestError("terminal cannot provide " + ", ".join(sorted(missing)))
    needs = " | ".join("XIAOTAI_NEED_" + need for need in available)
    # The voice monitoring service shares audio and signaling with calls. It
    # does not imply a camera or the video-only live_view feature.
    terminal = (
        "/* Generated from the selected board and product. */\n#pragma once\n"
        f"#define XT_AVAILABLE_NEEDS ({needs})\n"
        f"#define XT_ENABLE_RECORDER {int('recorder' in chosen['applications'])}\n"
        f"#define XT_ENABLE_MONITOR {int('voice_intercom' in chosen['applications'])}\n"
    )
    product_config = gen.render(root, board.manifest_path, root / product, tirtc=True)
    return {"terminal_product.h": terminal.encode("ascii"),
            "xiaotai_terminal_config.h": product_config["xiaotai_product_config.h"]}
