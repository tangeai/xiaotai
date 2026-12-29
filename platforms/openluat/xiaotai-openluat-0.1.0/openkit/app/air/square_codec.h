#pragma once
#include "xt_video.h"
/* Single owner on the shared Air media worker. QVGA capture stays open
 * across JPEG quality changes. No RTC or UI code in the board adapter. */
int air_square_open(unsigned width, unsigned height, unsigned quality);
int air_square_encode(xt_jpeg_t *out);
void air_square_close(void);
int air_square_pack(void *dst,const void *src);
