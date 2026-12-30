# SPDX-License-Identifier: MIT
"""Resolve product defaults and standalone assembly for C, CMake and SDK inputs."""
from copy import deepcopy

from . import product_registry
from .platforms import BUDGET_PLUGINS, PROJECT_PLUGINS
from .platforms._common import RESOURCE_KEYS as KEYS, ConfigError
from .platforms.beken import managed_values  # Re-export for existing callers.
# Preserve the existing imports used by IDF staging and image verification.
from .platforms.esp_idf_budget import FACTORY_OFFSET, NO_EXTERNAL_RAM, TIRTC_INTERNAL_KIB, partition_overhead
from .platforms.esp_idf_project import (
    FACTORY_SLOT_BYTES, MIB, P4_PARTITIONS, S3_PARTITIONS, check_factory_updater, flash_size,
    configure_memory, psram_defaults, stage_factory_updater, supports_s31_single_slot, write_declared_partitions,
)

# Planning allowances in KiB (flash, internal RAM, external RAM). These are
# estimates, not measured high-water marks. Dynamic buffers are added below.
ALLOWANCES = {
    "runtime": (768, 64, 0), "wifi": (512, 64, 0), "audio": (96, 24, 0),
    "display": (24, 8, 0), "touch": (8, 2, 0), "camera": (320, 32, 0),
    "call": (64, 12, 0), "wechat": (24, 4, 0), "ai_talk": (64, 16, 0),
    "room": (48, 12, 0), "video_call": (96, 8, 0), "live_view": (64, 8, 0),
    "remote_control": (64, 8, 0),  # Reserve the same P2P allowance as live_view, without camera buffers.
    "lua": (256, 8, 256), "tirtc": (1024, 48, 512),
}


def _project_plugin(board):
    platform = board.get("platform")
    plugin = PROJECT_PLUGINS.get(platform) if isinstance(platform, str) else None
    if plugin is None:
        raise ConfigError(f"平台 {platform!r} 缺少独立工程插件")
    return plugin


def select(board, product):
    """Never mutate the physical manifest or re-resolve features on the pruned view."""
    plugin = _project_plugin(board)
    features = set(product["features"])
    profile = product["interaction"]["profile"]
    disabled = set()
    if profile == "headless-key":
        disabled.add("display")
    if profile != "touch-full":
        disabled.add("touch")
    if not features.intersection({"live_view", "video_call"}):
        disabled.add("camera")
    if not product["interaction"]["voice_control"] and not any(
            "audio" in product_registry.FEATURE_CAPABILITIES[f] for f in features):
        disabled.update(("audio", "microphone", "speaker"))

    board = deepcopy(board)
    plugin.prune_wiring(board["wiring"], frozenset(disabled))
    for role in disabled:
        board["peripherals"].pop(role, None)
    board["capabilities"] = [c for c in board["capabilities"] if c.split("-")[0] not in disabled]
    return board


def runtime_defaults(product):
    """Use the same numeric tokens in the generated header and component builds."""
    return (
        ("PRODUCT_VOICE_CONTROL", str(int(product["interaction"]["voice_control"]))),
        ("PRODUCT_RING_TIMEOUT_S", str(product["call_policy"]["ring_timeout_s"])),
    )


def compile_defaults(defaults):
    flags = " ".join(f"XIAOTAI_{name}={value}" for name, value in defaults)
    return [
        "if(NOT CMAKE_SCRIPT_MODE_FILE AND NOT CMAKE_BUILD_EARLY_EXPANSION)",
        f"    add_compile_definitions({flags})",
        "endif()",
    ]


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
    platform = board.get("platform")
    adjust_costs = BUDGET_PLUGINS.get(platform) if isinstance(platform, str) else None
    if adjust_costs is None:
        raise ConfigError(f"平台 {platform!r} 缺少资源预算插件")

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
    costs["reserved"] = resources.get("reserved_bytes", {})
    adjust_costs(board, costs)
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
    """Configure only the selected platform's standalone SDK project."""
    _project_plugin(board).configure(project, board)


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
