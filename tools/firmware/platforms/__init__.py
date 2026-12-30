# SPDX-License-Identifier: MIT
"""Built-in platform plugins. Manifest values select a key, never a Python import."""

from . import beken, byle, esp_idf, esp_idf_budget, esp_idf_project, linux

# Each plugin provides validate_drivers(board) and button_capacity(board).
# This registry does not grant build or release support to a platform.
WIRING_PLUGINS = {
    "esp-idf": esp_idf,
    "beken": beken,
    "byle": byle,
    "linux": linux,
}

# Only boards with discrete MCU wiring use the shared component budget.
# SDK-managed and kernel-managed devices have no such estimates.
BUDGET_PLUGINS = {
    "esp-idf": esp_idf_budget.adjust_costs,
}

# Standalone products prune hardware routes before budgeting, then configure
# the staged project from the same selection. Shared apps keep all devices.
PROJECT_PLUGINS = {
    "esp-idf": esp_idf_project,
}


def wiring_plugin(platform):
    return WIRING_PLUGINS.get(platform) if isinstance(platform, str) else None
