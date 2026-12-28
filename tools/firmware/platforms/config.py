# SPDX-License-Identifier: MIT
"""Built-in generators for registered boards, independent of build dispatch."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Callable

from . import beken, esp_idf_config, linux
from ._common import PlatformConfig


@dataclass(frozen=True)
class ConfigPlugin:
    # Validation uses the physical board. Rendering uses the budgeted assembly.
    render: Callable[[dict, Callable[[str], str]], PlatformConfig]
    validate: Callable[[Path, dict], None] | None = None


CONFIG_PLUGINS = {
    "esp-idf": ConfigPlugin(esp_idf_config.render_config, esp_idf_config.validate_config),
    "beken": ConfigPlugin(beken.render_config),
    "linux": ConfigPlugin(linux.render_config),
}
