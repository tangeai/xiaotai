# SPDX-License-Identifier: MIT
"""Resolve the standalone assembly before emitting C, CMake or SDK inputs."""
from copy import deepcopy
import re

from . import product_registry

# Planning allowances in KiB (flash, internal RAM, external RAM). These are
# estimates, not measured high-water marks. Dynamic buffers are added below.
ALLOWANCES = {
    "runtime": (768, 64, 0), "wifi": (512, 64, 0), "audio": (96, 24, 0),
    "display": (24, 8, 0), "touch": (8, 2, 0), "camera": (320, 32, 0),
    "call": (64, 12, 0), "wechat": (24, 4, 0), "ai_talk": (64, 16, 0),
    "room": (48, 12, 0), "video_call": (96, 8, 0), "live_view": (64, 8, 0),
    "lua": (256, 8, 256), "tirtc": (1024, 48, 512),
}
KEYS = ("flash_bytes", "ram_bytes", "psram_bytes")
MIB = 1 << 20


def select(board, product):
    """Never mutate the physical manifest or re-resolve features on the pruned view."""
    board = deepcopy(board)
    wiring = board["wiring"]
    devices = wiring["devices"]
    features = set(product["features"])
    profile = product["interaction"]["profile"]
    disabled = set()
    if profile == "headless-key":
        disabled.add("display")
        devices.pop("display", None)
    if profile != "touch-full":
        disabled.add("touch")
        for key in list(devices.get("display", {})):
            if key.startswith("touch_"):
                del devices["display"][key]
    if not features.intersection({"live_view", "video_call"}):
        disabled.add("camera")
        devices.pop("camera", None)
        if "camera_power" in wiring.get("hooks", []):
            wiring["hooks"].remove("camera_power")
    if not product["interaction"]["voice_control"] and not any(
            "audio" in product_registry.FEATURE_CAPABILITIES[f] for f in features):
        disabled.update(("audio", "microphone", "speaker"))
        devices.pop("audio", None)
        if "amp" in wiring.get("hooks", []):
            wiring["hooks"].remove("amp")
    for role in disabled:
        board["peripherals"].pop(role, None)
    board["capabilities"] = [c for c in board["capabilities"] if c.split("-")[0] not in disabled]
    return board


def components(product):
    features = set(product["features"])
    shared = ["xiaotai_framework"]
    if features & {"call", "video_call", "wechat"}:
        shared.append("xiaotai_call")
    if "wechat" in features:
        shared.append("xiaotai_contacts")
    if "room" in features:
        shared.append("xiaotai_intercom")
    if "ai_talk" in features:
        shared.append("xiaotai_ai_chat")
    return shared


def budget(board, product, tirtc=False):
    resources = board["resources"]
    devices = board["wiring"]["devices"]
    names = ["runtime", "wifi", *sorted(devices.keys() & {"audio", "camera", "display"})]
    if "touch" in board["capabilities"]:
        names.append("touch")
    if tirtc:
        names.append("tirtc")
    names.extend(product["features"])
    names.extend(product["plugins"])
    costs = {name: dict(zip(KEYS, (v * 1024 for v in ALLOWANCES[name]))) for name in names}
    costs["reserved"] = resources.get("reserved_bytes", {})
    padding = -costs["reserved"].get("flash_bytes", 0) % 4096
    costs["partitions"] = {"flash_bytes": 65536 + padding}
    if "display" in devices:
        costs["display"]["ram_bytes"] += devices["display"].get("transfer_pixels", 0) * 2
    if "audio" in devices:
        bus = board["wiring"]["buses"]["i2s"]
        costs["audio"]["ram_bytes"] += bus.get("dma_descriptors", 4) * bus.get("dma_frames", 240) * 8
    if "camera" in devices:
        camera = board["peripherals"]["camera"]
        costs["camera"]["psram_bytes"] = (camera["width"] * camera["height"] * 2
                                          * devices["camera"].get("buffers", 2))
    total = {k: sum(c.get(k, 0) for c in costs.values()) for k in KEYS}
    return {"components": costs, "total": total, "capacity": {k: resources.get(k) for k in KEYS}}


def errors(report):
    for key, used in report["total"].items():
        capacity = report["capacity"][key]
        if capacity is None and key == "ram_bytes":  # Legacy boards omit internal RAM.
            continue
        if used > (capacity or 0):
            detail = ", ".join(f"{n}={c[key]}" for n, c in report["components"].items() if c.get(key))
            yield dict(file="board.json", path="/resources/" + key, code="OVER_BUDGET",
                       message=f"Estimated {used} bytes, capacity {capacity} ({detail}).",
                       hint="Confirm capacity, reduce reservations or disable optional features.")


def configure(project, board):
    """Use a factory-only layout for new projects. Never replace registered layouts."""
    resources = board["resources"]
    flash = resources["flash_bytes"]
    if flash not in {n * MIB for n in (4, 8, 16, 32, 64, 128)}:
        raise ValueError("Unsupported flash capacity")
    size = f"{flash // MIB}MB"
    defaults = project / "sdkconfig.defaults"
    text = defaults.read_text().replace("FLASHSIZE_16MB", "FLASHSIZE_" + size)
    text = text.replace('FLASHSIZE="16MB"', f'FLASHSIZE="{size}"')
    if not resources["psram_bytes"]:
        text = re.sub(r"(?m)^CONFIG_SPIRAM.*\n", "", text) + "\n# CONFIG_SPIRAM is not set\n"
    elif resources.get("octal_memory") is False:
        text = text.replace("CONFIG_SPIRAM_MODE_OCT=y", "CONFIG_SPIRAM_MODE_QUAD=y")
    defaults.write_text(text)
    # Keep any reserved tail outside the factory image, aligned to an erase sector.
    factory = (flash - 65536 - resources.get("reserved_bytes", {}).get("flash_bytes", 0)) & ~4095
    (project / "partitions.csv").write_text(
        "# Name, Type, SubType, Offset, Size\n"
        "nvs, data, nvs, 0x9000, 0x6000\n"
        "phy_init, data, phy, 0xf000, 0x1000\n"
        f"factory, app, factory, 0x10000, {factory:#x}\n")
    devices = board["wiring"]["devices"]
    # The standalone startup does not install the signalling engine.
    optional = {"mqtt": "signalling", "esp32-camera": "camera", "esp_new_jpeg": "camera", "esp_video": "camera",
                "esp_h264": "camera", "esp_lcd_st7796": "display", "esp_lcd_co5300": "display"}
    # Profiles pin each registry dependency in a two-line name/version block.
    manifest = project / "main/idf_component.yml"
    text = manifest.read_text()
    for dep, role in optional.items():
        if role not in devices:
            text = re.sub(rf"(?m)^  espressif/{dep}:\n    version: .*\n", "", text)
    manifest.write_text(text)
    (project / "dependencies.lock").unlink(missing_ok=True)
