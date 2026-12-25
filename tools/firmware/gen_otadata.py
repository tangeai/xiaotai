#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate an ESP-IDF initial otadata image pointing to a chosen OTA slot.

Matches ESP-IDF v6.1.1 esp_ota_select_entry_t in
components/bootloader_support/include/esp_flash_partitions.h and
bootloader_common_ota_select_crc() in
components/bootloader_support/src/bootloader_common_loader.c /
components/app_update/otatool.py.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import struct
import sys
import zlib

OTADATA_SECTOR_SIZE = 0x1000
OTADATA_PARTITION_SIZE = 2 * OTADATA_SECTOR_SIZE  # 8192 bytes (2 sectors)
MAX_OTA_SLOTS = 16

# esp_ota_img_states_t values from esp_flash_partitions.h
ESP_OTA_IMG_NEW = 0x0
ESP_OTA_IMG_PENDING_VERIFY = 0x1
ESP_OTA_IMG_VALID = 0x2
ESP_OTA_IMG_INVALID = 0x3
ESP_OTA_IMG_ABORTED = 0x4
ESP_OTA_IMG_UNDEFINED = 0xFFFFFFFF


def otadata_crc32(ota_seq: int) -> int:
    """Compute esp_rom_crc32_le(UINT32_MAX, (uint8_t*)&ota_seq, 4)."""
    if not (1 <= ota_seq < 0xFFFFFFFF):
        raise ValueError(f"ota_seq out of valid range: {ota_seq}")
    return zlib.crc32(struct.pack("<I", ota_seq), 0xFFFFFFFF) & 0xFFFFFFFF


def otadata_entry(ota_seq: int, ota_state: int) -> bytes:
    """One esp_ota_select_entry_t: sequence number, unused label, state, CRC of the sequence number."""
    return struct.pack("<I20sII", ota_seq, b"\xff" * 20, ota_state, otadata_crc32(ota_seq))


def active_entry(otadata: bytes) -> tuple[int, int, int] | None:
    """(sector, ota_seq, ota_state) of the entry the bootloader follows, None if neither is valid.

    Same rule as bootloader_common_get_active_otadata(): the highest sequence number
    among the entries with a matching CRC that are not INVALID or ABORTED.
    """
    best = None
    for sector in range(2):
        ota_seq, _, ota_state, crc = struct.unpack_from("<I20sII", otadata, sector * OTADATA_SECTOR_SIZE)
        if not 1 <= ota_seq < 0xFFFFFFFF or crc != otadata_crc32(ota_seq):
            continue
        if ota_state in (ESP_OTA_IMG_INVALID, ESP_OTA_IMG_ABORTED):
            continue
        if best is None or ota_seq > best[1]:
            best = (sector, ota_seq, ota_state)
    return best


def build_otadata_image(
    slot: int = 0,
    partition_size: int = OTADATA_PARTITION_SIZE,
    ota_state: int = ESP_OTA_IMG_VALID,
) -> bytes:
    """Build a dual-sector otadata binary selecting ota_<slot> on first boot.

    Sector 0 (0x0000) holds esp_ota_select_entry_t with ota_seq = slot + 1,
    seq_label = 20 * 0xFF, ota_state = ESP_OTA_IMG_VALID (matching IDF
    bootloader_utility.c set_actual_ota_seq()), and CRC32(ota_seq).
    Sector 1 (0x1000) remains erased (all 0xFF).
    """
    if not (0 <= slot < MAX_OTA_SLOTS):
        raise ValueError(f"OTA slot must be in 0..{MAX_OTA_SLOTS - 1}, got {slot}")
    if partition_size != OTADATA_PARTITION_SIZE:
        raise ValueError(
            f"otadata partition size must be {OTADATA_PARTITION_SIZE} (0x{OTADATA_PARTITION_SIZE:x}), "
            f"got {partition_size}"
        )
    return otadata_entry(slot + 1, ota_state).ljust(partition_size, b"\xff")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--slot", type=int, default=0, help="target OTA slot index (default: 0 for ota_0)")
    parser.add_argument("--size", type=lambda v: int(v, 0), default=OTADATA_PARTITION_SIZE,
                        help="otadata partition size in bytes (hex or decimal, default: 0x2000)")
    parser.add_argument("--output", type=Path, required=True, help="output binary path inside build dir")
    args = parser.parse_args(argv)
    try:
        image = build_otadata_image(slot=args.slot, partition_size=args.size)
    except ValueError as exc:
        parser.error(str(exc))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(image)
    return 0


if __name__ == "__main__":
    sys.exit(main())
