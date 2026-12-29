#pragma once
#include "xt_video.h"
/* Share the codec on the one media thread. 'buf' holds at least 640*480
 * native RGB565 pixels. Never queue a borrowed frame across a new decode. */
int xt_jpeg_receive(uint8_t *jpeg,unsigned size,uint16_t *buf,unsigned pixels,xt_picture_t *out);
/* Optional JPEG source rotation relative to the native CSDK orientation.
 * The 180 degree mode requires QVGA and leaves sensor settings intact. */
int xt_camera_start_oriented(unsigned degrees);
