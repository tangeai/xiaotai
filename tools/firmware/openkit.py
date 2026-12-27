# SPDX-License-Identifier: MIT
"""Bind each OpenKit board to its physical BSP and default 3.0 assembly."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import sys

from .board_registry import Board, ManifestError


@dataclass(frozen=True)
class Port:
    product: str
    target: str
    bsp: str
    variant: str
    modem: str
    package: str

    @property
    def video(self) -> bool:
        return self.target == "ec718hm"

    @property
    def touch(self) -> bool:
        return self.variant != "lite"


PORTS = {
    "nt26f6d0-lite": Port("voice-keys", "ec718pm", "TiRTC-EC718PM-Lite", "lite", "NT26F6D0", "F6D_D"),
    "nt26f6d0-pro": Port("voice-touch", "ec718pm", "TiRTC-EC718PM-Pro", "pro", "NT26F6D0", "F6D_D"),
    "nt26f9d0-pro": Port("video-touch", "ec718hm", "TiRTC-EC718HM-Pro", "hm-pro", "NT26F9D0", "F9D_D"),
}


def validate_board(data: dict) -> None:
    port = PORTS.get(data["id"])
    if not port or data["target"] != port.target:
        raise ManifestError("OpenKit board/target has no matching BSP")
    if (data["schema_version"] != 2 or data.get("status") != "bring-up"
            or data["sdk"] != {"name": "OpenKit", "version": "1.7.0"}
            or data["variants"] != [{"name": "default", "default": True}]
            or any(field in data for field in ("wiring", "coprocessors"))):
        raise ManifestError("expected an OpenKit 1.7.0 schema 2 bring-up board with the default variant")
    flash = (8 if port.video else 4) * 1024 * 1024
    if data.get("resources", {}).get("flash_bytes") != flash:
        raise ManifestError("OpenKit internal flash capacity differs from the selected module", "/resources")
    caps = {"aec", "audio", "buttons", "cellular", "display"}
    if port.touch:
        caps.add("touch")
    if port.video:
        caps.add("camera-mjpeg")
    if set(data["capabilities"]) != caps:
        raise ManifestError("OpenKit capabilities differ from the selected BSP", "/capabilities")
    devices = data["peripherals"]
    expected = {"display", "buttons", "microphone", "speaker"}
    expected.update(caps & {"touch"})
    if port.video:
        expected.add("camera")
    if set(devices) != expected or any(d.get("presence") != "required" for d in devices.values()):
        raise ManifestError("OpenKit requires all peripherals of the selected BSP", "/peripherals")
    display = devices["display"]
    panel = ("color-lcd", "ST7789", 320, 240, 16) if port.touch else ("text-oled", "SSD1306", 128, 64, 1)
    if (tuple(display.get(k) for k in ("kind", "part", "width", "height", "color_bits")) != panel
            or display.get("full_ui_capable", False) is not port.touch):
        raise ManifestError("OpenKit display does not match the selected BSP", "/peripherals/display")
    if port.touch and devices["touch"].get("part") != "FT6336":
        raise ManifestError("OpenKit touch controller must be FT6336")
    if port.video and (devices["camera"].get("part"), devices["camera"].get("codec")) != ("GC032A", "mjpeg"):
        raise ManifestError("OpenKit video requires GC032A and MJPEG")
    names = ["vol_down", "vol_up", "main"] if port.touch else ["aux1", "main", "aux2"]
    if [k["name"] for k in data.get("keys", [])] != names or devices["buttons"].get("count") != len(names):
        raise ManifestError("OpenKit keys must follow the physical KEY0/KEY1/KEY2 order", "/keys")
    if any(k.get("software_readable") is not True or k.get("role") != "user" for k in data["keys"]):
        raise ManifestError("OpenKit expects three readable application keys", "/keys")
    if any(devices[key].get("channels") != 1 for key in ("microphone", "speaker")):
        raise ManifestError("OpenKit requires mono audio")


def select(root: Path, board: Board, product: Path | None) -> tuple[Port, Path]:
    import generate_3_0_config as gen

    port = PORTS[board.id]
    path = Path("products") / port.product / "product.json"
    if product is not None and (root / product).resolve() != (root / path).resolve():
        raise ManifestError(f"{board.id} requires --product {port.product}")
    from .terminal_config import validate_profile

    physical, resolved = gen.validate(root, board.manifest_path, root / path)
    validate_profile(physical, resolved)
    if resolved["id"] != port.product:
        raise ManifestError("OpenKit product ID must match its directory")
    return port, path


def command(root: Path, board: Board, product: Path | None, out: Path | None,
            tirtc_dir: Path | str | None) -> list[str]:
    port, path = select(root, board, product)
    args = [sys.executable, "tools/build_openkit.py", "--board", board.id, "--product", str(path)]
    if out is not None:
        args.extend(["--out", str(out)])
    if tirtc_dir is not None:
        if not port.video or not str(tirtc_dir):
            raise ManifestError("only the video BSP accepts an external TiRTC SDK")
        args.extend(["--tirtc-dir", str(tirtc_dir)])
    return args
