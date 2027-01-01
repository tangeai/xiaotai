# SPDX-License-Identifier: MIT
"""ESP-IDF standalone wiring, project defaults and flash layouts."""
import re
import shutil
import subprocess
import sys
from pathlib import Path

from .. import board_codegen, wake_words
from .esp_idf_budget import FACTORY_OFFSET, partition_overhead

MIB = 1 << 20


def add_wake_options(parser):
    parser.add_argument("--kws-xiaozhi", choices=("tiny", "small"),
                        help="embed one xiaozhi-wake model in a shared ESP-IDF build")
    parser.add_argument("--kws-phrase", help="override product wake words with one pinyin or ARPAbet phrase")


def wake_options(parser, args):
    if args.kws_phrase is not None:
        if not args.kws_xiaozhi:
            parser.error("--kws-phrase requires --kws-xiaozhi")
        try:
            args.kws_phrase = wake_words.normalize([args.kws_phrase])[0]
        except ValueError as exc:
            parser.error(str(exc))
    if not args.kws_xiaozhi:
        return []
    if not args.board:
        parser.error("--kws-xiaozhi requires --board")
    return ["--kws-xiaozhi", args.kws_xiaozhi] + (
        ["--kws-phrase", args.kws_phrase] if args.kws_phrase else [])


def stage_wake(out, product, tier, phrase):
    # Only normalized pronunciations enter CMake. An explicit empty product
    # list disables detection and must never select the legacy fallback.
    if "ai_talk" not in product["features"]:
        return b""
    local = product["interaction_policy"]["voice"].get("local", {})
    default = "" if "wake_words" in local else "ni hao xiao tai"
    if not (phrase or default or local.get("wake_words")):
        return b""
    cache = out / "build/xiaozhi"
    source = out / "project/generated" / f"xiaozhi_{tier}.c"
    script = Path(__file__).resolve().parents[1] / "fetch_xiaozhi_wake_models.py"
    try:
        subprocess.run([sys.executable, str(script), "--cache-dir", str(cache),
                        "--model", f"xzwk-v1-{tier}.xzwk",
                        "--embed-out", str(source)], check=True)
    except subprocess.CalledProcessError as exc:
        raise ValueError("xiaozhi-wake model verification failed") from exc
    return (f'set(XT_KWS_XIAOZHI "{tier}")\n'
            f'set(XT_WAKE_PHRASE "{phrase or default}")\n').encode("ascii")


def prune_wiring(wiring, disabled):
    """Capture inactive expander levels while all physical routes are still present."""
    devices = wiring["devices"]
    if "gpio_expander" in devices:
        devices["gpio_expander"]["levels"] = board_codegen.expander_off_levels(devices)
    if "display" in disabled:
        devices.pop("display", None)
        wiring["buses"].pop("dsi", None)
    if "touch" in disabled:
        devices.pop("touch", None)
        for key in list(devices.get("display", {})):
            if key.startswith("touch_"):
                del devices["display"][key]
    if "camera" in disabled:
        devices.pop("camera", None)
    if "audio" in disabled:
        devices.pop("audio", None)
        devices.pop("adc", None)
    for role, hook in (("display", "backlight"), ("camera", "camera_power"),
                       ("audio", "amp"), ("audio", "amp_power")):
        if role in disabled and hook in wiring.get("hooks", []):
            wiring["hooks"].remove(hook)


P4_PARTITIONS = {
    "legacy-dual-ota": (
        "# Name,     Type, SubType,  Offset,    Size,      Flags\n"
        "nvs,        data, nvs,      0x9000,    0x4000,\n"
        "otadata,    data, ota,      0xD000,    0x2000,\n"
        "phy_init,   data, phy,      0xF000,    0x1000,\n"
        "ota_0,      app,  ota_0,    0x10000,   0x730000,\n"
        "ota_1,      app,  ota_1,    0x740000,  0x730000,\n"
        "coredump,   data, coredump, 0xE70000,  0x10000,\n"
        "storage,    data, spiffs,   0xE80000,  0x180000,\n"
    ),
    "factory-dual-ota": (
        "# Name,     Type, SubType,  Offset,    Size,      Flags\n"
        "nvs,        data, nvs,      0x9000,    0x4000,\n"
        "otadata,    data, ota,      0xD000,    0x2000,\n"
        "phy_init,   data, phy,      0xF000,    0x1000,\n"
        "factory,    app,  factory,  0x10000,   0x1F0000,\n"
        "ota_0,      app,  ota_0,    0x200000,  0x730000,\n"
        "ota_1,      app,  ota_1,    0x930000,  0x730000,\n"
        "coredump,   data, coredump, 0x1060000, 0x10000,\n"
        "storage,    data, spiffs,   0x1070000, 0x180000,\n"
    ),
}


S3_PARTITIONS = {
    # The table 2.x (2.0.0 and later) installed. An app-only upgrade keeps the
    # board's own table, so these rows must not drift from it.
    "legacy-dual-ota": (
        "# Name,     Type, SubType,  Offset,    Size,      Flags\n"
        "nvs,        data, nvs,      0x9000,    0x6000,\n"
        "phy_init,   data, phy,      0xF000,    0x1000,\n"
        "otadata,    data, ota,      0x10000,   0x2000,\n"
        "ota_0,      app,  ota_0,    0x20000,   0x700000,\n"
        "ota_1,      app,  ota_1,    0x720000,  0x700000,\n"
    ),
}


FACTORY_SLOT_BYTES = 0x1F0000


def _write_factory_partition(project, resources):
    # Keep any reserved tail outside the factory image, aligned to an erase sector.
    reserved = resources.get("reserved_bytes", {}).get("flash_bytes", 0)
    factory = resources["flash_bytes"] - reserved - partition_overhead(reserved)
    if factory <= 0:
        raise ValueError("No space for factory partition")
    table = (
        "# Name, Type, SubType, Offset, Size\n"
        "nvs, data, nvs, 0x9000, 0x6000\n"
        "phy_init, data, phy, 0xf000, 0x1000\n"
        f"factory, app, factory, {FACTORY_OFFSET:#x}, {factory:#x}\n")
    (project / "partitions.csv").write_bytes(table.encode("utf-8"))


def supports_s31_single_slot(board):
    # Launcher settings live in a separate NVS partition absent from the single-slot table.
    wiring = board.get("wiring")
    return board.get("target") == "esp32s31" and bool(wiring) and "launcher_wifi" not in wiring


def write_declared_partitions(project, board, *, s31_single_slot=False):
    """Leave the chip profile intact unless a layout was explicitly selected."""
    if s31_single_slot:
        if not supports_s31_single_slot(board):
            raise ValueError("Incompatible S31 single-slot layout")
        _write_factory_partition(project, board["resources"])
        return True
    for section, tables in (("p4", P4_PARTITIONS), ("s3", S3_PARTITIONS)):
        layout = board.get("wiring", {}).get(section, {}).get("partition_layout")
        if layout:
            (project / "partitions.csv").write_bytes(tables[layout].encode("ascii"))
            return True
    return False


def check_factory_updater(board, updater_path):
    """Refuse an image the board cannot take. Check it before creating any output."""
    layout = board.get("wiring", {}).get("p4", {}).get("partition_layout")
    if layout != "factory-dual-ota":
        raise ValueError("factory updater requires wiring.p4.partition_layout = factory-dual-ota")
    if not updater_path.is_file():
        raise ValueError(f"missing factory updater image: {updater_path}")
    size = updater_path.stat().st_size
    if size == 0 or size > FACTORY_SLOT_BYTES:
        raise ValueError(
            f"factory updater image {updater_path} ({size} bytes) must be 1..{FACTORY_SLOT_BYTES} bytes"
        )


def stage_factory_updater(project, board, updater_path):
    """Copy a validated C6 factory updater image into project/factory/c6-updater.img."""
    check_factory_updater(board, updater_path)
    dest = project / "factory" / "c6-updater.img"
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(updater_path, dest)
    return dest


def flash_size(board):
    """The FLASHSIZE name configure() can lay out, or None. Check it before creating any output."""
    flash = board["resources"]["flash_bytes"]
    return f"{flash // MIB}MB" if flash in {n * MIB for n in (4, 8, 16, 32, 64, 128)} else None


def psram_defaults(text, resources):
    """Apply board memory wiring without changing the chip profile's flash layout."""
    if not resources["psram_bytes"]:
        return re.sub(r"(?m)^CONFIG_SPIRAM.*\n", "", text) + "\n# CONFIG_SPIRAM is not set\n"
    if resources.get("octal_memory") is False:
        text = text.replace("CONFIG_SPIRAM_MODE_OCT=y", "CONFIG_SPIRAM_MODE_QUAD=y")
    if 'CONFIG_IDF_TARGET="esp32s3"' in text:
        # Recover shared instruction/data SRAM for full-duplex internal AEC on
        # all ESP32-S3 PSRAM boards (both Octal and Quad). Keep the internal
        # DMA reserve and Wi-Fi buffer counts intact.
        text += (
            "\nCONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y\n"
            "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=64\n"
            "# CONFIG_ESP_WIFI_IRAM_OPT is not set\n"
            "# CONFIG_ESP_WIFI_RX_IRAM_OPT is not set\n"
        )
    return text


def configure_memory(project, board):
    resources = board["resources"]
    size = flash_size(board)
    if not size:
        raise ValueError("Unsupported flash capacity")
    defaults = project / "sdkconfig.defaults"
    text = defaults.read_text(encoding="utf-8").replace("FLASHSIZE_16MB", "FLASHSIZE_" + size)
    text = text.replace('FLASHSIZE="16MB"', f'FLASHSIZE="{size}"')
    defaults.write_text(psram_defaults(text, resources), encoding="utf-8")


def configure(project, board):
    """Use a factory-only layout for new projects. Never replace registered layouts."""
    configure_memory(project, board)
    if not write_declared_partitions(project, board):
        _write_factory_partition(project, board["resources"])
    devices = board["wiring"]["devices"]
    panel = devices.get("display", {}).get("driver")
    # The standalone startup does not install the signalling engine.
    optional = {"mqtt": "signalling", "esp32-camera": "camera", "esp_new_jpeg": "camera", "esp_video": "camera",
                "esp_h264": "camera", "esp_lcd_st7796": "st7796", "esp_lcd_co5300": "co5300"}
    # Profiles pin each registry dependency in a two-line name/version block.
    manifest = project / "main/idf_component.yml"
    text = manifest.read_text(encoding="utf-8")
    for dep, role in optional.items():
        needed = panel == role if role in ("st7796", "co5300") else role in devices
        if not needed:
            text = re.sub(rf"(?m)^  espressif/{dep}:\n    version: .*\n", "", text)
    manifest.write_text(text, encoding="utf-8")
    (project / "dependencies.lock").unlink(missing_ok=True)
