#ifndef VISION_CAMERA_H
#define VISION_CAMERA_H
#include <stdint.h>

#define VISION_CAMERA_WIDTH 640u
#define VISION_CAMERA_HEIGHT 480u
#define VISION_NV12_BYTES (VISION_CAMERA_WIDTH * VISION_CAMERA_HEIGHT * 3u / 2u)

/* Called only by the monitor worker. The existing media owner can preempt
 * this camera at any time. A successful call copies one complete NV12 frame. */
int rv1106_vision_camera_frame(uint8_t buffer[VISION_NV12_BYTES]);
/* Keep the standalone lease for an in-session camera restart. */
void rv1106_vision_camera_close(int release_lease);
#endif
