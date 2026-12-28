// SPDX-License-Identifier: MIT
#include "codec_jpeg_test.h"
#include <string.h>

int main(void)
{
    exercise();
    uint8_t previous[sizeof output];
    memcpy(previous, output, sizeof output);
    uint32_t alignment;
    assert(!ops->open_jpeg(&config, 1, &stream, &alignment));
    uint32_t n = encode(sizeof output, XIAOTAI_OK);
    assert(memcmp(previous, output, n));
    /* SOF0 identifies baseline, with 2x2 Y and 1x1 Cb/Cr. */
    uint32_t i = 2;
    while (i + 19 <= n && (output[i] != 255 || output[i + 1] != 192)) ++i;
    assert(i + 19 <= n && output[i + 4] == 8 && output[i + 9] == 3);
    assert(output[i + 11] == 0x22 && output[i + 14] == 0x11 && output[i + 17] == 0x11);
    encode(n - 1, XIAOTAI_ERR_INVALID_SIZE);
    encode(n, XIAOTAI_OK);
    assert(!ops->stream.close(stream, 0));
    return 0;
}
