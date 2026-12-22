#include "xiaotai_pcm_stream.h"

#include <stdlib.h>
#include <string.h>

#define PCM_BLOCK_BYTES 8192U
#define PCM_BLOCK_COUNT ((XIAOTAI_PCM_CLIP_MAX_BYTES + PCM_BLOCK_BYTES - 1U) / PCM_BLOCK_BYTES)
#define PCM_MIN_BYTES 4000U

struct xiaotai_pcm_clip {
    size_t bytes;
    uint8_t *blocks[PCM_BLOCK_COUNT];
};

void xiaotai_pcm_clip_free(xiaotai_pcm_clip_t *clip)
{
    if (clip == NULL) return;
    size_t remaining = clip->bytes;
    for (size_t i = 0; i < PCM_BLOCK_COUNT && clip->blocks[i] != NULL; ++i) {
        size_t used = remaining < PCM_BLOCK_BYTES ? remaining : PCM_BLOCK_BYTES;
        memset(clip->blocks[i], 0, used);
        free(clip->blocks[i]);
        remaining -= used;
    }
    free(clip);
}

xiaotai_pcm_clip_result_t xiaotai_pcm_clip_download(
    xiaotai_stream_read_fn read_fn, void *context, int expected_bytes,
    xiaotai_pcm_clip_t **clip_out, size_t *received_out)
{
    if (clip_out == NULL || received_out == NULL) return XIAOTAI_PCM_CLIP_INVALID;
    *clip_out = NULL;
    *received_out = 0U;
    if (read_fn == NULL || expected_bytes < -1 ||
        (expected_bytes >= 0 &&
         ((unsigned)expected_bytes < PCM_MIN_BYTES || (expected_bytes & 1) != 0)))
        return XIAOTAI_PCM_CLIP_INVALID;
    if (expected_bytes > (int)XIAOTAI_PCM_CLIP_MAX_BYTES) return XIAOTAI_PCM_CLIP_TOO_LARGE;

    xiaotai_pcm_clip_t *clip = calloc(1U, sizeof(*clip));
    if (clip == NULL) return XIAOTAI_PCM_CLIP_NO_MEMORY;
    size_t limit = expected_bytes < 0 ? XIAOTAI_PCM_CLIP_MAX_BYTES : (size_t)expected_bytes;
    xiaotai_pcm_clip_result_t result = XIAOTAI_PCM_CLIP_OK;
    while (clip->bytes < limit) {
        uint8_t first;
        int count = read_fn(context, &first, 1U);
        if (count != 1) {
            if (count != 0) result = XIAOTAI_PCM_CLIP_READ_FAILED;
            break;
        }
        size_t block = clip->bytes / PCM_BLOCK_BYTES;
        size_t size = limit - clip->bytes;
        if (size > PCM_BLOCK_BYTES) size = PCM_BLOCK_BYTES;
        uint8_t *pcm = malloc(size);
        if (pcm == NULL) {
            result = XIAOTAI_PCM_CLIP_NO_MEMORY;
            break;
        }
        clip->blocks[block] = pcm;
        pcm[0] = first;
        ++clip->bytes;
        size_t used = 1U;
        while (used < size) {
            count = read_fn(context, pcm + used, size - used);
            if (count <= 0 || (size_t)count > size - used) break;
            used += (size_t)count;
            clip->bytes += (size_t)count;
        }
        if (used < size) {
            if (count != 0) result = XIAOTAI_PCM_CLIP_READ_FAILED;
            break;
        }
    }
    if (result == XIAOTAI_PCM_CLIP_OK && expected_bytes < 0 && clip->bytes == limit) {
        uint8_t overflow;
        int count = read_fn(context, &overflow, 1U);
        if (count > 0) result = XIAOTAI_PCM_CLIP_TOO_LARGE;
        else if (count < 0) result = XIAOTAI_PCM_CLIP_READ_FAILED;
    }
    if (result == XIAOTAI_PCM_CLIP_OK &&
        (clip->bytes < PCM_MIN_BYTES || (clip->bytes & 1U) != 0U ||
         (expected_bytes >= 0 && clip->bytes != limit)))
        result = XIAOTAI_PCM_CLIP_INVALID;

    *received_out = clip->bytes;
    if (result == XIAOTAI_PCM_CLIP_OK) *clip_out = clip;
    else xiaotai_pcm_clip_free(clip);
    return result;
}

const int16_t *xiaotai_pcm_clip_frame(const xiaotai_pcm_clip_t *clip, size_t offset,
                                     size_t *samples)
{
    if (offset >= clip->bytes / sizeof(int16_t)) {
        *samples = 0U;
        return NULL;
    }
    size_t byte = offset * sizeof(int16_t);
    size_t in_block = byte % PCM_BLOCK_BYTES;
    size_t available = clip->bytes - byte;
    if (available > PCM_BLOCK_BYTES - in_block) available = PCM_BLOCK_BYTES - in_block;
    *samples = available / sizeof(int16_t);
    return (const int16_t *)(clip->blocks[byte / PCM_BLOCK_BYTES] + in_block);
}
