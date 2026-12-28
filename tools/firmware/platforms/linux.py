# SPDX-License-Identifier: MIT
"""Embedded Linux delegates physical wiring to the device tree."""

from .. import board_codegen
from ._common import PlatformConfig, WiringError


def render_config(board, quote):
    return PlatformConfig(
        files={"xiaotai_board_gen.c": board_codegen.render_integrated(board, quote)},
        sdk_cmake=["set(XIAOTAI_GENERATED_BOARD ON)"],
    )


def button_capacity(board):
    # This route describes only a network coprocessor, never GPIO keys.
    return None


def validate_drivers(board):
    # The device tree owns all physical routes. Only the shared logical
    # network reference can be selected here. validate_routes checks its key.
    wiring = board["wiring"]
    devices = wiring.get("devices") if isinstance(wiring, dict) else None
    network = devices.get("network") if isinstance(devices, dict) else None
    if (not isinstance(network, dict) or set(wiring) != {"devices"} or set(devices) != {"network"}
            or set(network) != {"driver", "coprocessor"} or network["driver"] != "hosted"):
        raise WiringError("/wiring", "Linux wiring selects a hosted network coprocessor only")
