# SPDX-License-Identifier: MIT
"""Resolve the standalone assembly before emitting C, CMake or SDK inputs."""
from copy import deepcopy
import re
import shutil

from . import board_codegen, product_registry
from .firmware_version import BK7258_BASELINES

# Planning allowances in KiB (flash, internal RAM, external RAM). These are
# estimates, not measured high-water marks. Dynamic buffers are added below.
ALLOWANCES = {
    "runtime": (768, 64, 0), "wifi": (512, 64, 0), "audio": (96, 24, 0),
    "display": (24, 8, 0), "touch": (8, 2, 0), "camera": (320, 32, 0),
    "call": (64, 12, 0), "wechat": (24, 4, 0), "ai_talk": (64, 16, 0),
    "room": (48, 12, 0), "video_call": (96, 8, 0), "live_view": (64, 8, 0),
    "lua": (256, 8, 256), "tirtc": (1024, 48, 512),
}
# These chips have no external memory bus, whatever a manifest declares. There
# the external share of "tirtc" shrinks to what the code asks for without it,
# and comes out of internal RAM: the SDK's default send buffer cap (100), the
# command ring (16) and the session task's stack (12). The two received-video
# slots are left out: a session starts without them.
NO_EXTERNAL_RAM = frozenset({"esp32c3", "esp32c6"})
TIRTC_INTERNAL_KIB = 100 + 16 + 12
KEYS = ("flash_bytes", "ram_bytes", "psram_bytes")
MIB = 1 << 20


def managed_values(board, quote):
    """Keep SDK capacity facts separate from IDF DMA/partition estimates."""
    for key in KEYS:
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


def select(board, product):
    """Never mutate the physical manifest or re-resolve features on the pruned view."""
    board = deepcopy(board)
    wiring = board["wiring"]
    devices = wiring["devices"]
    if "gpio_expander" in devices:
        devices["gpio_expander"]["levels"] = board_codegen.expander_off_levels(devices)
    features = set(product["features"])
    profile = product["interaction"]["profile"]
    disabled = set()
    if profile == "headless-key":
        disabled.add("display")
        devices.pop("display", None)
        wiring["buses"].pop("dsi", None)
        if "backlight" in wiring.get("hooks", []):
            wiring["hooks"].remove("backlight")
    if profile != "touch-full":
        disabled.add("touch")
        devices.pop("touch", None)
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
        devices.pop("adc", None)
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
    # Cloud RTC admits just one active session. Count the larger transient
    # workspace once, but keep both features' flash and all transport costs.
    if "ai_talk" in costs and "room" in costs:
        peak = max(costs[name]["ram_bytes"] for name in ("ai_talk", "room"))
        costs["ai_talk"]["ram_bytes"] = costs["room"]["ram_bytes"] = 0
        costs["ai_or_room"] = {"ram_bytes": peak}
    if "call" in costs and board["target"] in NO_EXTERNAL_RAM:
        # A slow hangup and a second call rejection can overlap (two 8 KiB stacks).
        costs["call"]["ram_bytes"] = max(costs["call"]["ram_bytes"], 2 * 8192)
    if tirtc and board["target"] in NO_EXTERNAL_RAM:
        costs["tirtc"]["ram_bytes"] += TIRTC_INTERNAL_KIB * 1024
        costs["tirtc"]["psram_bytes"] = 0
    costs["reserved"] = resources.get("reserved_bytes", {})
    padding = -costs["reserved"].get("flash_bytes", 0) % 4096
    costs["partitions"] = {"flash_bytes": 65536 + padding}
    if "display" in devices:
        panel = devices["display"]
        costs["display"]["ram_bytes"] += panel.get("transfer_pixels", 0) * 2
        if panel.get("driver") == "co5300":
            # The generated const table uses 12-byte descriptors on 32-bit
            # targets (including pointer and padding), plus parameter arrays.
            costs["display"]["flash_bytes"] += sum(
                12 + len(data) for _, data, _ in panel.get("init_commands", ()))
        if panel.get("driver") == "st7701":
            disp = board["peripherals"]["display"]
            costs["display"]["psram_bytes"] += disp["width"] * disp["height"] * 2 * panel["buffers"]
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


def write_declared_partitions(project, board):
    """Write the dual-slot table declared under wiring.p4 or wiring.s3, if any."""
    for section, tables in (("p4", P4_PARTITIONS), ("s3", S3_PARTITIONS)):
        layout = board.get("wiring", {}).get(section, {}).get("partition_layout")
        if layout:
            (project / "partitions.csv").write_text(tables[layout], encoding="ascii", newline="\n")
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
        return text.replace("CONFIG_SPIRAM_MODE_OCT=y", "CONFIG_SPIRAM_MODE_QUAD=y")
    return text


def configure(project, board):
    """Use a factory-only layout for new projects. Never replace registered layouts."""
    resources = board["resources"]
    flash = resources["flash_bytes"]
    size = flash_size(board)
    if not size:
        raise ValueError("Unsupported flash capacity")
    defaults = project / "sdkconfig.defaults"
    text = defaults.read_text().replace("FLASHSIZE_16MB", "FLASHSIZE_" + size)
    text = text.replace('FLASHSIZE="16MB"', f'FLASHSIZE="{size}"')
    defaults.write_text(psram_defaults(text, resources))
    if not write_declared_partitions(project, board):
        # Keep any reserved tail outside the factory image, aligned to an erase sector.
        factory = (flash - 65536 - resources.get("reserved_bytes", {}).get("flash_bytes", 0)) & ~4095
        (project / "partitions.csv").write_text(
            "# Name, Type, SubType, Offset, Size\n"
            "nvs, data, nvs, 0x9000, 0x6000\n"
            "phy_init, data, phy, 0xf000, 0x1000\n"
            f"factory, app, factory, 0x10000, {factory:#x}\n")
    devices = board["wiring"]["devices"]
    panel = devices.get("display", {}).get("driver")
    # The standalone startup does not install the signalling engine.
    optional = {"mqtt": "signalling", "esp32-camera": "camera", "esp_new_jpeg": "camera", "esp_video": "camera",
                "esp_h264": "camera", "esp_lcd_st7796": "st7796", "esp_lcd_co5300": "co5300"}
    # Profiles pin each registry dependency in a two-line name/version block.
    manifest = project / "main/idf_component.yml"
    text = manifest.read_text()
    for dep, role in optional.items():
        needed = panel == role if role in ("st7796", "co5300") else role in devices
        if not needed:
            text = re.sub(rf"(?m)^  espressif/{dep}:\n    version: .*\n", "", text)
    manifest.write_text(text)
    (project / "dependencies.lock").unlink(missing_ok=True)


# Private to the generated standalone target. No platform handles cross the
# renderer boundary. Only the startup unit binds the renderer to a sink.
FRAME_SINK_HEADER = b"""// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

enum { MAX_STRIP_ROWS = 2 };
typedef struct {
    uint16_t width, height, strip_rows;
    bool swap_bytes;
} frame_config_t;

typedef struct {
    xiaotai_err_t (*begin)(frame_config_t *frame);
    xiaotai_err_t (*write)(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels);
    xiaotai_err_t (*finish)(void);
} xiaotai_frame_sink_t;

extern const xiaotai_frame_sink_t xiaotai_frame_sink;
xiaotai_err_t xiaotai_home_start(const xiaotai_frame_sink_t *sink);
"""

HOME_SOURCE = b"""// SPDX-License-Identifier: MIT
#include <stdio.h>
#include "xiaotai_frame_sink.h"
#include "xiaotai_product_config.h"
#include "xiaotai/framework.h"
#if XIAOTAI_ENABLE_COLOR
#include "xiaotai/touch_ui.h"

static xiaotai_err_t present(const xiaotai_status_panel_area_t *area, const uint16_t *pixels, void *ctx)
{
    const xiaotai_frame_sink_t *sink = ctx;
    return sink->write(area->x, area->y, area->width, area->height, pixels);
}
#else
#include "status_panel_font.h"
#endif

xiaotai_err_t xiaotai_home_start(const xiaotai_frame_sink_t *sink)
{
    frame_config_t frame;
    xiaotai_err_t err = sink->begin(&frame);
    if (err != XIAOTAI_OK) return err;
    const uint16_t width = frame.width, height = frame.height;
    static uint16_t row[XIAOTAI_SCREEN_WIDTH * MAX_STRIP_ROWS];
    if (!width || width > XIAOTAI_SCREEN_WIDTH || !height || !frame.strip_rows ||
        frame.strip_rows > MAX_STRIP_ROWS) return XIAOTAI_ERR_INVALID_ARG;
    const char *title = xiaotai_app_home();
#if XIAOTAI_ENABLE_COLOR
    static xiaotai_ui_t ui;
    static xiaotai_ui_view_t view;
    const xiaotai_status_panel_config_t config = {
        .width = width, .height = height, .strip = row, .strip_rows = frame.strip_rows,
        .swap_bytes = frame.swap_bytes, .present = present, .ctx = (void *)sink,
    };
    err = xiaotai_ui_init(&ui, &config);
    if (err != XIAOTAI_OK) return err;
    snprintf(view.title, sizeof(view.title), "%s", title);
    snprintf(view.lines[0].text, sizeof(view.lines[0].text), "%s", XIAOTAI_PRODUCT_FEATURES);
    err = xiaotai_ui_draw(&ui, &view, NULL);
    if (err != XIAOTAI_OK) return err;
#else
    for (unsigned y = 0; y < height; ++y) {
        const unsigned r = y % frame.strip_rows;
        uint16_t *line = row + r * width;
        for (unsigned x = 0; x < width; ++x) line[x] = 0;
        for (unsigned i = 0; y < STATUS_PANEL_GLYPH_ROWS && title[i] && i * 6 + 5 <= width; ++i) {
            unsigned c = (unsigned char)title[i];
            if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            if (c < STATUS_PANEL_FIRST_CHAR || c >= STATUS_PANEL_FIRST_CHAR + STATUS_PANEL_GLYPHS) continue;
            unsigned bits = status_panel_font[c - STATUS_PANEL_FIRST_CHAR][y];
            for (unsigned x = 0; x < 5; ++x) line[i * 6 + x] = bits & (16u >> x) ? 0xffff : 0;
        }
        if (r + 1 < frame.strip_rows && y + 1 < height) continue;
        err = sink->write(0, y - r, width, r + 1, row);
        if (err != XIAOTAI_OK) return err;
    }
#endif
    return sink->finish();
}
"""
