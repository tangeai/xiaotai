// SPDX-License-Identifier: MIT
#include "encoder.h"

/* No raw-frame encoder is available through the device abstraction yet.
 * Native JPEG capture does not need an encoder. */
const media_encoder_ops_t *media_encoder_for(xiaotai_video_mode_t mode)
{
    (void)mode;
    return NULL;
}
