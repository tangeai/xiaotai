# SPDX-License-Identifier: MIT
"""ESP-IDF memory placement, partition alignment and wired peripheral costs."""

# These chips have no external memory bus, whatever a manifest declares. There
# the external share of "tirtc" shrinks to what the code asks for without it,
# and comes out of internal RAM: the SDK's default send buffer cap (100), the
# command ring (16) and the session task's stack (12). The two received-video
# slots are left out: a session starts without them.
NO_EXTERNAL_RAM = frozenset({"esp32c3", "esp32c6"})
TIRTC_INTERNAL_KIB = 100 + 16 + 12

FACTORY_OFFSET = 0x10000
SECTOR_BYTES = 4096


def partition_overhead(reserved_flash):
    """Charge the factory prefix and the padding before the reserved tail."""
    return FACTORY_OFFSET + (-reserved_flash % SECTOR_BYTES)


def adjust_costs(board, costs):
    """Update the selected components in bytes before the shared capacity check."""
    devices = board["wiring"]["devices"]
    if "call" in costs and board["target"] in NO_EXTERNAL_RAM:
        # A slow hangup and a second call rejection can overlap (two 8 KiB stacks).
        costs["call"]["ram_bytes"] = max(costs["call"]["ram_bytes"], 2 * 8192)
    if "tirtc" in costs and board["target"] in NO_EXTERNAL_RAM:
        costs["tirtc"]["ram_bytes"] += TIRTC_INTERNAL_KIB * 1024
        costs["tirtc"]["psram_bytes"] = 0
    costs["partitions"] = {"flash_bytes": partition_overhead(costs["reserved"].get("flash_bytes", 0))}
    if "display" in devices:
        panel = devices["display"]
        costs["display"]["ram_bytes"] += panel.get("transfer_pixels", 0) * 2
        if panel.get("driver") == "co5300":
            # The generated const table uses 12-byte descriptors on 32-bit
            # targets (including pointer and padding), plus parameter arrays.
            costs["display"]["flash_bytes"] += sum(
                12 + len(data) for _, data, _ in panel.get("init_commands", ()))
        if panel.get("driver") == "st7701":
            disp = board["peripherals"]["display"]
            costs["display"]["psram_bytes"] += disp["width"] * disp["height"] * 2 * panel["buffers"]
    if "audio" in devices:
        bus = board["wiring"]["buses"]["i2s"]
        costs["audio"]["ram_bytes"] += bus.get("dma_descriptors", 4) * bus.get("dma_frames", 240) * 8
    if "camera" in devices:
        camera = board["peripherals"]["camera"]
        costs["camera"]["psram_bytes"] = (camera["width"] * camera["height"] * 2
                                          * devices["camera"].get("buffers", 2))
