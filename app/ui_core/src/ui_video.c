// SPDX-License-Identifier: MIT
#include "ui_internal.h"

xiaotai_err_t xiaotai_ui_video_set(uint8_t display, const xiaotai_ui_video_source_t *source,
                                 uint32_t generation)
{
    if (!ui_access_begin()) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t err = ui_video_install(display, source, generation, NULL);
    ui_access_end();
    return err;
}
