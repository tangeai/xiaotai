// SPDX-License-Identifier: MIT
/* Pre-media desk replays must never open a device or start local collection. */
#include "xiaotai/board_ops.h"
#include "xiaotai/media_control.h"
#include <stdlib.h>

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return NULL; }

xiaotai_media_status_t xiaotai_media_mix_start(uint64_t generation, uint64_t prompt, uint32_t id, uint32_t gap)
{
    (void)generation; (void)prompt; (void)id; (void)gap;
    abort();
}

xiaotai_media_status_t xiaotai_media_enable_local(uint64_t generation, const xiaotai_media_local_options_t *options)
{
    (void)generation; (void)options;
    abort();
}

xiaotai_media_status_t xiaotai_media_get_local_status(uint64_t generation, xiaotai_media_local_status_t *status)
{
    (void)generation; (void)status;
    abort();
}

xiaotai_media_status_t xiaotai_media_take_local_clip(uint64_t generation, xiaotai_media_local_clip_t *clip)
{
    (void)generation; (void)clip;
    abort();
}

xiaotai_media_status_t xiaotai_media_return_local_clip(uint64_t generation, xiaotai_media_local_clip_t *clip)
{
    (void)generation; (void)clip;
    abort();
}

xiaotai_media_status_t __wrap_xiaotai_media_set_inputs(uint64_t generation, bool silence,
                                                      xiaotai_media_camera_gate_t camera)
{
    (void)generation; (void)silence; (void)camera;
    abort();
}

xiaotai_media_status_t xiaotai_media_playback_progress(uint64_t generation, bool end, bool *drained, uint64_t *done)
{
    (void)generation; (void)end; (void)drained; (void)done;
    abort();
}

xiaotai_media_status_t xiaotai_media_load_prompt(uint32_t id, const uint8_t *wav, size_t bytes)
{
    (void)id; (void)wav; (void)bytes;
    abort();
}
