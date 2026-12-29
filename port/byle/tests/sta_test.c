// SPDX-License-Identifier: MIT
#include "sta_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed at line %d\n", __LINE__); abort(); } } while (0)

/* Synthetic vectors. CRC-16/XMODEM independently computed over [4, size-2). */
static const uint8_t open_frame[] = {0xaa, 0x55, 0, 4, 0xa5, 'A', 0, 0, 0x7c, 0xae};
static const uint8_t closed_frame[] = {0xaa, 0x55, 0, 9, 0xa5, 'a', 'b', 'c', 0,
                                       'x', 'y', 'z', 0, 0x81, 0x55};
static const uint8_t up[] = {0xaa, 0x55, 0, 2, 0x54, 3, 0xf2, 0x18};
static const uint8_t down[] = {0xaa, 0x55, 0, 2, 0x54, 0, 0xc2, 0x7b};
static byle_sta_t s;
static uint32_t seen;
static int calls;
static xiaotai_err_t result;
static size_t short_by;

static void clean(unsigned phase)
{
    CHECK(s.phase == phase);
    for (size_t i = 0; i < sizeof s.scratch; ++i) CHECK(s.scratch[i] == 0);
}

static xiaotai_err_t capture(void *ctx, uint32_t id, const uint8_t *frame, size_t n, size_t *copied)
{
    CHECK(ctx == &s && id > seen && id == s.generation && s.phase == BYLE_STA_SENDING);
    CHECK(byle_sta_check_config(frame, n) == XIAOTAI_OK);
    CHECK(byle_sta_reset(&s, id) == XIAOTAI_ERR_BUSY);
    CHECK(byle_sta_status(&s, id, up, sizeof up) == XIAOTAI_ERR_BUSY);
    CHECK(byle_sta_submit(&s, capture, &s, open_frame + 5, 1, NULL, 0) == XIAOTAI_ERR_BUSY);
    if (n == sizeof open_frame) CHECK(!memcmp(frame, open_frame, n));
    else if (n == sizeof closed_frame) CHECK(!memcmp(frame, closed_frame, n));
    else {
        CHECK(n == 105 && frame[3] == 99 && frame[37] == 0 && frame[102] == 0);
        CHECK(frame[103] == 0xd4 && frame[104] == 0x27);
    }
    seen = id;
    ++calls;
    *copied = n - short_by;
    return result;
}

static xiaotai_err_t submit(void)
{
    return byle_sta_submit(&s, capture, &s, closed_frame + 5, 3, closed_frame + 9, 3);
}

static void bounds(void)
{
    uint8_t a[33], b[65];
    memset(a, 'X', sizeof a);
    memset(b, 'Y', sizeof b);
    CHECK(byle_sta_submit(&s, NULL, NULL, a, 1, NULL, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    CHECK(byle_sta_submit(NULL, capture, &s, a, 1, NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(byle_sta_submit(&s, capture, &s, NULL, 1, b, 1) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(byle_sta_submit(&s, capture, &s, a, 1, NULL, 1) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(byle_sta_submit(&s, capture, &s, a, 0, b, 1) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(byle_sta_submit(&s, capture, &s, a, 33, b, 1) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(byle_sta_submit(&s, capture, &s, a, 1, b, 65) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(byle_sta_submit(&s, capture, &s, a, 1, b, SIZE_MAX) == XIAOTAI_ERR_INVALID_SIZE);
    a[1] = b[1] = 0;
    CHECK(byle_sta_submit(&s, capture, &s, a, 2, b, 1) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(byle_sta_submit(&s, capture, &s, a, 1, b, 2) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(!calls && !s.generation);
    clean(BYLE_STA_IDLE);
    a[1] = 'X';
    b[1] = 'Y';
    CHECK(byle_sta_submit(&s, capture, &s, a, 32, b, 64) == XIAOTAI_OK);
    clean(BYLE_STA_PENDING);
    CHECK(byle_sta_reset(&s, seen) == XIAOTAI_OK);
    CHECK(byle_sta_submit(&s, capture, &s, open_frame + 5, 1, NULL, 0) == XIAOTAI_OK);
    CHECK(calls == 2);
    clean(BYLE_STA_PENDING);
    CHECK(byle_sta_reset(&s, seen) == XIAOTAI_OK);
}

static void frames(void)
{
    const uint8_t extra[] = {0xaa, 0x55, 0, 7, 0xa5, 'A', 0, 'B', 0, 'C', 0, 0x48, 0x73};
    const uint8_t missing[] = {0xaa, 0x55, 0, 4, 0xa5, 'A', 0, 'B', 0x14, 0x28};
    const uint8_t binary[] = {0xaa, 0x55, 0, 5, 0xa5, 0xff, 0, 0x80, 0, 0x59, 0x08};
    CHECK(byle_sta_check_config(extra, sizeof extra) == XIAOTAI_ERR_INVALID_RESPONSE);
    CHECK(byle_sta_check_config(missing, sizeof missing) == XIAOTAI_ERR_INVALID_RESPONSE);
    CHECK(byle_sta_check_config(binary, sizeof binary) == XIAOTAI_OK);
    CHECK(byle_sta_check_config(NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(byle_sta_check_config(closed_frame, SIZE_MAX) == XIAOTAI_ERR_INVALID_SIZE);
    /* Each vector fills 105 bytes with a valid CRC but overflows one field. */
    uint8_t fmax[105] = {0xaa, 0x55, 0, 99, 0xa5};
    memset(fmax + 5, 'X', 31);
    memset(fmax + 37, 'Y', 65);
    fmax[103] = 0x54;
    fmax[104] = 0xa0;
    CHECK(byle_sta_check_config(fmax, sizeof fmax) == XIAOTAI_ERR_INVALID_RESPONSE);
    fmax[36] = fmax[37] = 'X';
    fmax[38] = 0;
    fmax[103] = 0xb5;
    fmax[104] = 0xdb;
    CHECK(byle_sta_check_config(fmax, sizeof fmax) == XIAOTAI_ERR_INVALID_RESPONSE);
    for (size_t i = 0; i < sizeof closed_frame; ++i) {
        uint8_t f[sizeof closed_frame];
        memcpy(f, closed_frame, sizeof f);
        CHECK(byle_sta_check_config(f, i) != XIAOTAI_OK);
        f[i] ^= 1;
        CHECK(byle_sta_check_config(f, sizeof f) != XIAOTAI_OK);
    }
}

static void attempts(void)
{
    result = XIAOTAI_ERR_NO_MEM;
    CHECK(submit() == XIAOTAI_ERR_NO_MEM);
    clean(BYLE_STA_IDLE);
    result = XIAOTAI_OK;
    short_by = 1;
    CHECK(submit() == XIAOTAI_ERR_INVALID_SIZE);
    clean(BYLE_STA_IDLE);
    const uint32_t failed = seen;
    short_by = 0;
    CHECK(submit() == XIAOTAI_OK && submit() == XIAOTAI_ERR_BUSY);
    const uint32_t old = seen;
    CHECK(byle_sta_status(&s, old, NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(byle_sta_status(&s, old, up, SIZE_MAX) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(byle_sta_status(&s, failed, up, sizeof up) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(byle_sta_status(&s, 0, up, sizeof up) == XIAOTAI_ERR_NOT_FOUND);
    const uint8_t unrelated[] = {0xaa, 0x55, 0, 2, 0x20, 3, 0x36, 0x85};
    const uint8_t trailing[] = {0xaa, 0x55, 0, 3, 0x54, 3, 0, 0xd7, 0x5d};
    CHECK(byle_sta_status(&s, old, unrelated, sizeof unrelated) == XIAOTAI_ERR_INVALID_RESPONSE);
    CHECK(byle_sta_status(&s, old, trailing, sizeof trailing) == XIAOTAI_ERR_INVALID_SIZE);
    uint8_t corrupt[sizeof up];
    memcpy(corrupt, up, sizeof up);
    corrupt[5] ^= 1;
    CHECK(byle_sta_status(&s, old, corrupt, sizeof corrupt) == XIAOTAI_ERR_INVALID_CRC);
    CHECK(byle_sta_status(&s, old, down, sizeof down) == XIAOTAI_OK);
    clean(BYLE_STA_PENDING);
    CHECK(byle_sta_reset(&s, old) == XIAOTAI_OK);
    CHECK(byle_sta_status(&s, old, up, sizeof up) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(submit() == XIAOTAI_OK);
    CHECK(byle_sta_status(&s, old, up, sizeof up) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(byle_sta_reset(&s, old) == XIAOTAI_ERR_NOT_FOUND);
    clean(BYLE_STA_PENDING);
    const uint8_t alternate[] = {0xaa, 0x55, 0, 2, 0xa6, 3, 0x87, 0xbb};
    CHECK(byle_sta_status(&s, seen, alternate, sizeof alternate) == XIAOTAI_OK);
    clean(BYLE_STA_LINK_INDICATED);
    CHECK(byle_sta_status(&s, seen, up, sizeof up) == XIAOTAI_OK);
    CHECK(byle_sta_status(&s, old, down, sizeof down) == XIAOTAI_ERR_NOT_FOUND);
    clean(BYLE_STA_LINK_INDICATED);
    CHECK(byle_sta_status(&s, seen, down, sizeof down) == XIAOTAI_OK);
    clean(BYLE_STA_IDLE);
    CHECK(byle_sta_status(&s, seen, up, sizeof up) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(calls == 6);
    s.generation = UINT32_MAX - 1;
    CHECK(submit() == XIAOTAI_OK && seen == UINT32_MAX);
    CHECK(byle_sta_reset(&s, seen) == XIAOTAI_OK);
    CHECK(submit() == XIAOTAI_ERR_INVALID_STATE && calls == 7);
    clean(BYLE_STA_IDLE);
}

int main(void)
{
    frames();
    bounds();
    attempts();
    return 0;
}
