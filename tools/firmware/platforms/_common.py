# SPDX-License-Identifier: MIT
"""Shared types and checks for board wiring and configuration plugins."""

from dataclasses import dataclass, field
from pathlib import Path
import re

RESOURCE_KEYS = ("flash_bytes", "ram_bytes", "psram_bytes")
SCHEMA_DIR = Path(__file__).resolve().parents[3] / "boards/schema"
SLAVE_VERSION_RE = re.compile(r"^[0-9]+\.[0-9]+\.[0-9]+\Z")
COPROCESSOR_KEY_RE = re.compile(r"^[a-z][a-z0-9_-]*\Z")
COPROCESSOR_TARGET_RE = re.compile(r"^[a-z0-9]+(?:-[a-z0-9]+)*\Z")
# Single-line safe identifier for C/CMake/path-safe coprocessor app_project values.
APP_PROJECT_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*\Z")
ESP_HOSTED_TARGETS = frozenset({
    "esp32", "esp32s2", "esp32s3", "esp32c2", "esp32c3", "esp32c5", "esp32c6", "esp32c61",
})
COPROCESSOR_ROLES = frozenset({"wifi", "ble", "thread", "cellular", "gpio"})
COPROCESSOR_BUSES = frozenset({"sdio", "spi", "spi-hd", "uart", "usb"})
COPROCESSOR_MODES = frozenset({"streaming", "packet"})
COPROCESSOR_STACKS = frozenset({"esp-hosted", "esp-at", "at-modem", "custom-rpc"})
COPROCESSOR_PROVISIONINGS = frozenset({"factory-updater", "partition-ota", "http-ota", "manual"})


class ConfigError(ValueError):
    """Manifest or SDK configuration cannot be generated."""


@dataclass
class PlatformConfig:
    """Preserve the board and SDK sections around shared CMake metadata."""

    files: dict[str, bytes] = field(default_factory=dict)
    board_cmake: list[str] = field(default_factory=list)
    sdk_cmake: list[str] = field(default_factory=list)
    header_values: list[tuple[str, str]] = field(default_factory=list)


class WiringError(ValueError):
    def __init__(self, path, message):
        super().__init__("wiring: " + message)
        self.path = path


def button_capacity(board):
    """Count routed inputs independently of the declared peripheral count."""
    if "sdk_managed" in board:
        devices = board["sdk_managed"]
    elif "wiring" in board and isinstance(board["wiring"], dict):
        devices = board["wiring"].get("devices")
    else:
        return None
    buttons = devices.get("buttons") if isinstance(devices, dict) else None
    if isinstance(buttons, list):
        return len(buttons)
    return int(isinstance(buttons, dict) and "pin" in buttons)


def gpio_fields(node, path):
    """Walk signal names, including indexed data buses and lists of keys."""
    if isinstance(node, list):
        for index, child in enumerate(node):
            yield from gpio_fields(child, f"{path}/{index}")
    elif isinstance(node, dict):
        for key, value in node.items():
            child = f"{path}/{key}"
            if key == "pin" or key.endswith("_pin"):
                yield child, value
            elif key.endswith("_pins") and isinstance(value, list):
                for index, pin in enumerate(value):
                    yield f"{child}/{index}", pin
            else:
                yield from gpio_fields(value, child)


def validate_coprocessors(board):
    """Validate optional top-level coprocessors and wiring-level coprocessor references."""
    def require(condition, pointer, message):
        if not condition:
            raise WiringError(pointer, message)

    coprocessors = board.get("coprocessors")
    wiring = board.get("wiring") if isinstance(board.get("wiring"), dict) else None
    buses = wiring.get("buses") if isinstance(wiring, dict) and isinstance(wiring.get("buses"), dict) else None
    devices = wiring.get("devices") if isinstance(wiring, dict) and isinstance(wiring.get("devices"), dict) else None

    if coprocessors is not None:
        require(board.get("schema_version") == 2, "/coprocessors", "coprocessors requires schema_version 2")
        require(isinstance(coprocessors, dict) and bool(coprocessors),
                "/coprocessors", "coprocessors must be a non-empty object")
        has_factory_updater = False
        for key, entry in coprocessors.items():
            prefix = f"/coprocessors/{key}"
            require(isinstance(key, str) and bool(COPROCESSOR_KEY_RE.fullmatch(key)),
                    prefix, f"invalid coprocessor key {key!r}")
            require(isinstance(entry, dict)
                    and {"target", "roles", "transport", "firmware"} <= entry.keys()
                    <= {"target", "module", "flash_bytes", "roles", "transport", "firmware"},
                    prefix, "missing or unknown coprocessor fields")

            target = entry["target"]
            require(isinstance(target, str) and bool(COPROCESSOR_TARGET_RE.fullmatch(target)),
                    prefix + "/target", f"invalid coprocessor target {target!r}")
            if "module" in entry:
                mod = entry["module"]
                require(isinstance(mod, str) and bool(mod.strip()) and "\n" not in mod and "\r" not in mod,
                        prefix + "/module", "coprocessor module must be a non-empty single-line string")
            if "flash_bytes" in entry:
                fb = entry["flash_bytes"]
                require(type(fb) is int and fb >= 1, prefix + "/flash_bytes",
                        "coprocessor flash_bytes must be a positive integer")

            roles = entry["roles"]
            require(isinstance(roles, list) and bool(roles)
                    and all(isinstance(r, str) and r in COPROCESSOR_ROLES for r in roles)
                    and len(set(roles)) == len(roles),
                    prefix + "/roles", "coprocessor roles must be a non-empty list of unique valid roles")

            transport = entry["transport"]
            require(isinstance(transport, dict)
                    and {"bus"} <= transport.keys() <= {"bus", "mode", "clock_khz", "bus_width"},
                    prefix + "/transport", "missing or unknown coprocessor transport fields")
            bus = transport["bus"]
            require(isinstance(bus, str) and bus in COPROCESSOR_BUSES,
                    prefix + "/transport/bus", f"invalid coprocessor transport bus {bus!r}")
            if "mode" in transport:
                require(isinstance(transport["mode"], str) and transport["mode"] in COPROCESSOR_MODES,
                        prefix + "/transport/mode", "invalid coprocessor transport mode")
            if "clock_khz" in transport:
                require(type(transport["clock_khz"]) is int and transport["clock_khz"] >= 1,
                        prefix + "/transport/clock_khz", "invalid coprocessor transport clock_khz")
            if "bus_width" in transport:
                require(type(transport["bus_width"]) is int and transport["bus_width"] in (1, 4),
                        prefix + "/transport/bus_width", "coprocessor bus_width must be 1 or 4")

            firmware = entry["firmware"]
            require(isinstance(firmware, dict)
                    and {"stack", "provisioning"} <= firmware.keys()
                    <= {"stack", "protocol_version", "app_project", "provisioning"},
                    prefix + "/firmware", "missing or unknown coprocessor firmware fields")
            stack = firmware["stack"]
            require(isinstance(stack, str) and stack in COPROCESSOR_STACKS,
                    prefix + "/firmware/stack", f"invalid coprocessor stack {stack!r}")
            provisioning = firmware["provisioning"]
            require(isinstance(provisioning, str) and provisioning in COPROCESSOR_PROVISIONINGS,
                    prefix + "/firmware/provisioning", f"invalid coprocessor provisioning {provisioning!r}")
            if provisioning == "factory-updater":
                has_factory_updater = True
            if stack == "esp-hosted":
                require(target in ESP_HOSTED_TARGETS,
                        prefix + "/target", f"esp-hosted target {target!r} is not an official Espressif target")
                require("protocol_version" in firmware,
                        prefix + "/firmware/protocol_version", "esp-hosted requires firmware.protocol_version")
            if "protocol_version" in firmware:
                ver = firmware["protocol_version"]
                require(isinstance(ver, str) and "\n" not in ver and bool(SLAVE_VERSION_RE.fullmatch(ver)),
                        prefix + "/firmware/protocol_version", "invalid coprocessor protocol_version")
            if "app_project" in firmware:
                proj = firmware["app_project"]
                require(isinstance(proj, str) and bool(APP_PROJECT_RE.fullmatch(proj)) and ".." not in proj,
                        prefix + "/firmware/app_project",
                        "coprocessor app_project must be a safe single-line identifier")

            if buses is not None:
                if bus in ("sdio", "spi"):
                    require(bus in buses, prefix + "/transport/bus",
                            f"coprocessor {key} requires wiring.buses.{bus}")
                elif bus == "spi-hd":
                    require("spi" in buses or "qspi" in buses, prefix + "/transport/bus",
                            f"coprocessor {key} requires wiring.buses.spi or wiring.buses.qspi")

        if buses is not None and isinstance(buses.get("sdio"), dict):
            require("slave_version" not in buses["sdio"], "/wiring/buses/sdio/slave_version",
                    "cannot mix top-level coprocessors with deprecated wiring.buses.sdio.slave_version")
        if wiring is not None and "p4" in wiring and has_factory_updater:
            p4 = wiring.get("p4")
            require(isinstance(p4, dict) and p4.get("partition_layout") == "factory-dual-ota",
                    "/wiring/p4/partition_layout",
                    "factory-updater coprocessor requires wiring.p4.partition_layout = factory-dual-ota")

    if devices is not None and isinstance(devices.get("network"), dict) and "coprocessor" in devices["network"]:
        network = devices["network"]
        ref = network["coprocessor"]
        require(network.get("driver") == "hosted", "/wiring/devices/network/coprocessor",
                "wiring.devices.network.coprocessor requires driver = hosted")
        require(isinstance(ref, str) and bool(COPROCESSOR_KEY_RE.fullmatch(ref)),
                "/wiring/devices/network/coprocessor", f"invalid coprocessor reference {ref!r}")
        require(isinstance(coprocessors, dict) and ref in coprocessors,
                "/wiring/devices/network/coprocessor",
                f"dangling coprocessor reference {ref!r}: not found in top-level coprocessors")
