#ifndef XIAOTAI_PCM_STREAM_H
#define XIAOTAI_PCM_STREAM_H

#include <stddef.h>
#include <stdint.h>

typedef int (*xiaotai_stream_read_fn)(void *context, void *output,
                                      size_t capacity);

#define XIAOTAI_PCM_CLIP_MAX_BYTES 320000U /* 20 s, 8 kHz mono S16LE */

typedef struct xiaotai_pcm_clip xiaotai_pcm_clip_t;
typedef enum {
    XIAOTAI_PCM_CLIP_OK = 0,
    XIAOTAI_PCM_CLIP_INVALID = -1,
    XIAOTAI_PCM_CLIP_TOO_LARGE = -2,
    XIAOTAI_PCM_CLIP_READ_FAILED = -3,
    XIAOTAI_PCM_CLIP_NO_MEMORY = -4,
} xiaotai_pcm_clip_result_t;

/* expected_bytes is -1 for decoded chunked HTTP. The result owns its PCM blocks. */
xiaotai_pcm_clip_result_t xiaotai_pcm_clip_download(
    xiaotai_stream_read_fn read_fn, void *context, int expected_bytes,
    xiaotai_pcm_clip_t **clip_out, size_t *received_out);
void xiaotai_pcm_clip_free(xiaotai_pcm_clip_t *clip);

/* Returns contiguous samples until the next block boundary or the end. */
const int16_t *xiaotai_pcm_clip_frame(const xiaotai_pcm_clip_t *clip, size_t offset,
                                     size_t *samples);

#endif
