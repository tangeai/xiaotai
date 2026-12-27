# SPDX-License-Identifier: MIT
"""Assemble the OpenKit translation units in the disposable SDK overlay."""
from __future__ import annotations

from pathlib import Path
import re

from .board_registry import Board
from .openkit import Port
from .openkit_sources import KIT, git, install
from .terminal_config import headers


APP = "firmware/openkit/app"
UNITS = {
    "port/openkit": ("os", "system", "kv", "input_pads"),
    "port/common": ("events_fallback", "kv_worker", "log_gate", "log_store"),
    "common/framework/src": ("framework", "commands", "settings", "task_scope"),
    "core/terminal/src": ("start", "terminal", "media_session"),
    "app/terminal/src": ("input",),
    "net/rtc/tirtc": ("terminal_streams", "terminal_session"),
    f"{APP}/main": ("main",),
}
INCLUDES = ("port/include", "port/openkit/include", "common/framework/include",
            "common/framework/internal")
# Only this target stages the terminal views and adapters. Their declarations
# are not part of the public framework, network or peripheral interfaces.
TERMINAL_HEADERS = {
    "core/terminal": ("terminal", "record_actions", "call_state"),
    "app/terminal": ("keys_view", "record_wave", "terminal_input"),
    "hal": ("button_filter",),
}


# A checkout-level boundary scan cannot see the inputs fetched by extract().
# Check C tokens in the actual overlay too, including inline sources. Logs and
# comments can still refer to the original SDK names.
_C_SOURCE = (".c", ".h", ".inc")
_C_NONCODE = re.compile(r"""//[^\n]*|/\*.*?\*/|"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'""", re.S)
_SDK_HEADER = re.compile(
    r'^\s*#\s*include\s*[<"](?:[^>"\n]*/)?(?:tiRTC(?:_stat)?|tgtrp|ticloudstorage)\.h[>"]',
    re.M | re.I,
)
_SDK_TOKEN = re.compile(
    r"\b(?:TiRtc\w*|TIRTC[A-Z]\w*|TIRTC_(?:OPT|EVENT|E|AUDIOSAMPLE|FRAME|NETCONN|IS)_\w+|"
    r"TIRTC_AUDIO_(?:AAC|ALAW|AMR|MAX|MIN|OPUS|PCM)|TIRTC_VIDEO_(?:H264|H265|JPEG|MAX|MIN)|"
    r"tgtrp_\w+|TGTRP_\w+|tirtc_conn_t|MAKE_CMDW|GET_CMD|GET_SN|RESPONSE_BIT)\b"
)


_UI_HW_HEADER = re.compile(
    r'^\s*#\s*include\s*[<"](?:[^>"\n]*/)?(?:liot_\w+|openkit_(?:pads|mono)|ssd1306_display|key_input|'
    r'network_manager|device_binding|audio_device|tirtc_runtime|tirtc_port\w*|'
    r'tirtc_video_perf|asset_io|asset_manifest|assets|font_cache)\.h[>"]', re.M,
)
_UI_HW_TOKEN = re.compile(
    r"\b(?:[Ll]iot\w+|openkit_(?:pads|wake|mono)_\w+|demo_(?:net_time|binding|oled|key)_\w+|tirtc_(?:port|assets?|video_perf)_\w+)\b"
)
_OWNER_HEADER = re.compile(r'^\s*#\s*include\s*[<"](?:[^>"\n]*/)?(?:terminal|xt_audio)\.h[>"]', re.M)
_OWNER_CALL = re.compile(r"\bxiaotai_terminal_(?:open|close|capture_claim|capture_return)\b")
_NATIVE_HW = re.compile(r"\b(?:[Ll]iot\w+|LIOT_\w+)\b")
_NATIVE_INCLUDE = re.compile(r'^\s*#\s*include\s*[<"][^>"\n]*\b(?:liot_\w+|terminal_input)\.h[>"]', re.M)
_VIEW_HEADER = re.compile(r'^\s*#\s*include\s*[<"][^>"\n]*\b(?:ui/|ui_controller\.h|tirtc_ui\.h)', re.M)


def _check_overlay_layer(rel: Path, text: str, code: str) -> None:
    """The pinned board services share a build tree, not unrestricted dependencies."""
    if ("ui" in rel.parts or rel.as_posix() == "recorder/page.c") and (
            _UI_HW_HEADER.search(text) or _UI_HW_TOKEN.search(code)):
        raise ValueError(f"{rel}: UI must use actions and snapshots")
    peripheral = rel.parts[0] == "keys" or "hal" in rel.parts or "drivers" in rel.parts
    if peripheral and (_NATIVE_HW.search(code) or _NATIVE_INCLUDE.search(text)):
        raise ValueError(f"{rel}: use input or display samples and keep vendor code in the port")
    if (peripheral or rel.parts[0] == "resource_store") and _VIEW_HEADER.search(text):
        raise ValueError(f"{rel}: bind UI services at product startup")
    if rel.name in {"audio_device.c", "tirtc_runtime.c", "tirtc_video.c"} and (
            _OWNER_HEADER.search(text) or _OWNER_CALL.search(code)):
        raise ValueError(f"{rel}: only the business owner may request or return media")


def check_transport(project: Path, adapters: set[Path]) -> None:
    for path in sorted(project.rglob("*")):
        rel = path.relative_to(project)
        if path.suffix not in _C_SOURCE or rel.parts[0] == "sdk" or path in adapters:
            continue
        text = path.read_text(encoding="utf-8-sig").replace("\\\n", "")
        text = _C_NONCODE.sub(lambda m: " " if m[0].startswith("/") else m[0], text)
        code = _C_NONCODE.sub(" ", text)
        _check_overlay_layer(rel, text, code)
        match = _SDK_HEADER.search(text) or _SDK_TOKEN.search(code)
        if match:
            raise ValueError(f"{rel}: move SDK reference {match[0].strip()} to net/rtc/tirtc")


def _view_sizes(project: Path) -> None:
    """Export immutable dimensions only, without filesystem APIs or installer arrays."""
    manifest = (project / "resource_store/asset_manifest.h").read_text(encoding="utf-8-sig")
    lines = ["// SPDX-License-Identifier: MIT", "#pragma once"]
    for key in ("BACKGROUND", "FONT", "FONT_META", "FONT_DIGITS", "ICON_PHONE", "ICON_WECHAT", "FACE_DATA"):
        values = re.findall(rf"^#define[ \t]+TIRTC_{key}_BYTES[ \t]+([1-9][0-9]*)U[ \t]*$", manifest, re.M)
        if len(values) != 1:
            raise ValueError(f"expected a single size for {key} in the asset manifest")
        lines.append(f"#define XT_VIEW_{key}_BYTES {values[0]}U")
    (project / "ui/view_sizes.h").write_bytes(("\n".join(lines) + "\n").encode("ascii"))


def assemble(root: Path, overlay: Path, board: Board, port: Port, product: Path) -> None:
    generated = headers(root, board, product)
    project = overlay / KIT / port.bsp
    # The pinned Git objects mix LF and CRLF. Normalize C sources only inside
    # this disposable overlay, never SDK files or user checkouts.
    for path in project.rglob("*"):
        if path.suffix not in _C_SOURCE or "sdk" in path.relative_to(project).parts:
            continue
        data = path.read_bytes()
        if b"\r\n" in data:
            path.write_bytes(data.replace(b"\r\n", b"\n"))
    patch = root / APP / "bsp" / (port.variant + ".patch")
    git(project, "apply", "--no-index", "--whitespace=error", "-",
        stdin=patch.read_bytes().replace(b"\r\n", b"\n"))

    if not port.touch:
        devices = project / "src/hal"
        devices.mkdir()
        for name in ("key_input.c", "ssd1306_display.c"):
            (project / "src/ui" / name).rename(devices / name)

    # Replace, rather than link a second copy of, the original per-product
    # implementations. Keep the existing object names and section placement.
    for unit, folder in (("g711_codec", "media"), ("dev_playout", "calls")):
        for extension in (".c", ".h"):
            location = folder if port.touch else ("src/media" if extension == ".c" else "include")
            filename = unit + extension
            target = project / location / filename
            if not target.is_file():
                raise ValueError(f"missing native media input: {filename}")
            install(root, "core/media/terminal/" + filename, target)
    for name in ("audio_free_guard.c", "audio_free_guard.h"):
        target = project / ("media" if port.touch else "src/media") / name
        install(root, "port/openkit/media/" + name, target)
    if port.touch:
        _view_sizes(project)
        for name in ("ui_face.c", "ui_face.h", "ui_pages.c", "settings_pages.c",
                     "ui_internal.h", "view_state.h", "view_assets.h"):
            install(root, "app/terminal/touch/" + name, project / "ui" / name)
        # Existing view publishers consume the same snapshot and action contract.
        (project / "ui/tirtc_ui.h").write_bytes(b'#include "view_state.h"\n')
        install(root, "net/terminal/src/call_intent.c", project / "ai/ai_call_protocol.c")
    dest = project / "xt3"
    dest.mkdir()

    def copy(name: str, target: str) -> None:
        if (dest / target).exists():
            raise ValueError(f"duplicate OpenKit build input: {target}")
        install(root, name, dest / target)

    for parent in INCLUDES:
        for path in sorted((root / parent).rglob("*.h")):
            copy(path.relative_to(root).as_posix(), "include/" + path.relative_to(root / parent).as_posix())
    terminal_headers = dict(TERMINAL_HEADERS)
    if port.touch:
        copy("net/terminal/src/call_compat.h", "include/call_compat.h")
        terminal_headers["net/terminal"] = ("call_intent",)
    for owner, names in terminal_headers.items():
        for name in names:
            path = f"xiaotai/terminal/{name}.h"
            copy(f"{owner}/internal/{path}", "include/" + path)
    if port.video:
        copy("net/rtc/tirtc/terminal_command.h", "include/terminal_command.h")
        copy("core/media/terminal/mjpeg.h", "include/xt_mjpeg.h")
        copy("core/media/terminal/record_level.h", "include/record_level.h")
        copy("core/media/terminal/record_ogg.h", "include/record_ogg.h")
        install(root, "app/terminal/touch/record_page.c", project / "recorder/page.c")
        install(root, "core/media/terminal/record_ogg.c", project / "recorder/ogg.c")
    for header in ("terminal_conn.h", "terminal_transport.h", "terminal_session.h"):
        copy("net/rtc/tirtc/" + header, "include/" + header)
    copy("port/common/kv_backend.h", "src/kv_backend.h")
    copy("common/framework/src/internal.h", "src/internal.h")
    copy(f"{APP}/openkit.mk", "openkit.mk")
    for filename, data in generated.items():
        (dest / "include" / filename).write_bytes(data)
    sources = []
    adapters = set()
    groups = dict(UNITS)
    if port.touch:
        groups["core/terminal/src"] += ("call_state",)
    else:
        groups["app/terminal/src"] += ("keys_view",)
        groups["port/openkit"] += ("mono_panel",)
    if port.video:
        groups["core/terminal/src"] += ("record_actions",)
        groups["app/terminal/src"] += ("record_wave",)
    for folder, units in groups.items():
        for unit in units:
            # Object basenames must not collide in the vendor static archive.
            name = f"src/xt_{unit}.c"
            copy(f"{folder}/{unit}.c", name)
            if folder == "net/rtc/tirtc":
                adapters.add(dest / name)
            sources.append(name)
    check_transport(project, adapters)
    (dest / "sources.mk").write_bytes(
        ("XT_INCLUDES := include\nXT_SOURCES := " + " ".join(sources) + "\n").encode("ascii")
    )
