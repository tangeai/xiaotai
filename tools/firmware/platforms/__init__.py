# SPDX-License-Identifier: MIT
"""Built-in wiring plugins. Manifest values select a key, never a Python import."""

from . import beken, esp_idf, linux

# Each plugin provides validate_drivers(board) and button_capacity(board).
# This registry does not grant build or release support to a platform.
WIRING_PLUGINS = {
    "esp-idf": esp_idf,
    "beken": beken,
    "linux": linux,
}


def wiring_plugin(platform):
    return WIRING_PLUGINS.get(platform) if isinstance(platform, str) else None
