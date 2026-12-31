# Waveshare ESP32-P4 adapters

For 3.0, select the board manifest and build from the repository root with ESP-IDF v6.1.1. Both targets use the [shared project](../../../firmware/esp-idf/app/) and [chip configuration (Chinese)](../../../firmware/esp-idf/common/chips/README.md).

| Display | Manifest | Build |
| --- | --- | --- |
| 3.5-inch | [Board settings](../../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json) | `python3 tools/build.py --board waveshare-esp32-p4-wifi6-touch-lcd-3-5` |
| 4.3-inch | [Board settings](../../../boards/waveshare/esp32p4-touch-lcd-43c/board.json) | `python3 tools/build.py --board waveshare-esp32p4-touch-lcd-43c-v10` |

## Legacy 4.3-inch project

The original project uses `hardware_board_config.h` for board-specific pins, codec and panel settings. The following files implement the family adapter for that project.

- `hardware_board.*` owns shared buses, power rails, and board capabilities.
- `camera_driver.*` owns the MIPI CSI/V4L2 device and borrowed USERPTR frame
  lifetime. A frame remains owned by the caller until `camera_driver_release`.
- `app_memory_policy.*` and `media_dma_reserve.*` own P4 internal/DMA/PSRAM
  allocation policy and the early DMA escrow.
- `video_frame_converter.*` and `video_yuv420_scaler.*` own the shared P4 pixel
  conversion and scaling primitives; session-specific encoder policy remains
  in each project's camera pipeline.
- `p4_video_capture.*` is an opt-in diagnostic at the encoded-video boundary.
  It is not part of camera ownership or normal media policy.
