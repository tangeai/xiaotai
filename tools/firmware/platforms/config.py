# SPDX-License-Identifier: MIT
"""Built-in generators for registered boards, independent of build dispatch."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Callable

from .. import board_registry
from . import beken, byle, esp_idf_config, linux
from ._common import PlatformConfig


@dataclass(frozen=True)
class ConfigPlugin:
    # Validation uses the physical board. Rendering uses the budgeted assembly.
    render: Callable[[dict, Callable[[str], str]], PlatformConfig]
    validate: Callable[[Path, dict], None] | None = None
    # Logical network routes and SDK-managed devices do not consume the MCU budget.
    pin_wiring: bool = True
    check_project: bool = True
    draft_project: str | None = None
    title: Callable[[dict], str] | None = None
    shared_components: Callable[[set[str], bool], tuple[str, ...]] | None = None
    standalone_requires: Callable[[set[str]], set[str]] | None = None
    preferred_stack: str | None = None
    product_components: Callable[[dict, list[str]], list[str]] | None = None

    def supports_external(self, board):
        return not self.pin_wiring or "wiring" in board


CONFIG_PLUGINS = {
    "esp-idf": ConfigPlugin(
        esp_idf_config.render_config, esp_idf_config.validate_config,
        draft_project=board_registry.GENERIC_APP, title=esp_idf_config.board_title,
        shared_components=esp_idf_config.shared_components,
        standalone_requires=esp_idf_config.standalone_requires, preferred_stack="esp-hosted",
    ),
    "beken": ConfigPlugin(beken.render_config, pin_wiring=False, check_project=False, preferred_stack="esp-hosted"),
    "byle": ConfigPlugin(byle.render_config, pin_wiring=False, product_components=byle.product_components),
    "linux": ConfigPlugin(linux.render_config, pin_wiring=False, preferred_stack="esp-hosted"),
}
