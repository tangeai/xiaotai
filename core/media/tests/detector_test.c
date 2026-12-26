// SPDX-License-Identifier: MIT
/* No sensor or inference runtime. Check the transform on synthetic byte
 * tensors in non-canonical order, including padding on input and output. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <math.h>
#include "xiaotai/port/os.h"
#include <stdio.h>
#include <string.h>
#include "xiaotai/hal_tensor.h"
#include "xiaotai/media_analysis.h"
#include "detector.h"

enum { WIDTH = 640, HEIGHT = 480, PITCH = WIDTH * 3 + 24, EXTRA = 8, FIELDS = 85 };
#define ROW(n) (3 * FIELDS * (n) + EXTRA)
static uint8_t pixels[WIDTH * HEIGHT * 3], input[PITCH * WIDTH];
static int8_t coarse[20][ROW(20)], fine[80][ROW(80)], medium[40][ROW(40)];
struct xiaotai_hal_tensor { int refs; };
static xiaotai_hal_tensor_t device;
static int busy, invalid, error, malformed, rollback;
static xiaotai_task_t owner;

static xiaotai_hal_tensor_format_t head(unsigned n)
{
    return (xiaotai_hal_tensor_format_t){
        .shape = {1, n, n, 3 * FIELDS}, .row_bytes = ROW(n), .bytes = ROW(n) * n,
        .scale = .01f, .signed_bytes = true
    };
}

xiaotai_err_t xiaotai_hal_tensor_open(uint32_t slot, xiaotai_hal_tensor_t **model,
                                      xiaotai_hal_tensor_input_t *in,
                                      xiaotai_hal_tensor_format_t *formats, uint32_t n)
{
    assert(slot == XT_IMAGE_MODEL_SLOT && n == 3 && device.refs == 0);
    assert(!xiaotai_task_borrow_current(&owner));
    if (rollback) {
        *model = NULL;
        return XIAOTAI_ERR_BUSY;
    }
    ++device.refs;
    *model = &device;
    *in = (xiaotai_hal_tensor_input_t){
        .data = input, .format = {
            .shape = {1, WIDTH, WIDTH, 3}, .bytes = sizeof(input), .row_bytes = PITCH,
        },
    };
    formats[0] = head(20);
    formats[1] = head(80);
    formats[2] = head(invalid ? 20 : 40);
    switch (malformed) {
    case 1: formats[0].shape[1] = 0; break;
    case 2: formats[1].shape[2] = UINT32_MAX; break;
    case 3: formats[2].shape[3] = 0; break;
    case 4: formats[0].row_bytes = 1; break;
    case 5: --formats[1].bytes; break;
    case 6: formats[2].scale = NAN; break;
    case 7: formats[0].scale = 0.f; break;
    case 8: formats[1].zero_point = 128; break;
    case 9: in->format.row_bytes = 0; break;
    case 10: --in->format.bytes; break;
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_tensor_reclaim(void)
{
    if (rollback) {
        assert(xiaotai_task_is_current(&owner));
        if (--rollback) return XIAOTAI_ERR_BUSY;
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_tensor_close(xiaotai_hal_tensor_t *model)
{
    assert(model == &device && device.refs == 1);
    assert(xiaotai_task_is_current(&owner));
    if (busy) return XIAOTAI_ERR_BUSY;
    --device.refs;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_tensor_run(xiaotai_hal_tensor_t *model, const void **out, uint32_t n)
{
    assert(model == &device && device.refs == 1 && n == 3 && !invalid);
    if (error == 2) return XIAOTAI_OK; /* Missing all outputs. */
    if (error) return XIAOTAI_FAIL;
    out[0] = coarse;
    out[1] = fine;
    out[2] = medium;
    return XIAOTAI_OK;
}

static void put(int8_t *cell, int score)
{
    for (int i = 0; i < 4; ++i) cell[i] = 50;
    cell[4] = 100;
    cell[5] = (int8_t)score;
}

static void analysis_limits(void)
{
    void *state = NULL;
    xiaotai_media_observation_t result = {0};
    const xiaotai_media_analyzer_t *a = &xiaotai_media_image_analyzer;
    assert(a->close(NULL) == XIAOTAI_MEDIA_INVALID);
    assert(a->close(&state) == XIAOTAI_MEDIA_OK);
    assert(a->sample(NULL, pixels, sizeof(pixels), WIDTH, HEIGHT, &result) == XIAOTAI_MEDIA_INVALID);
    assert(a->sample(&state, pixels, sizeof(pixels) - 1, WIDTH, HEIGHT, &result) == XIAOTAI_MEDIA_INVALID);
    assert(a->sample(&state, pixels, sizeof(pixels), 65536U, 65536U, &result) == XIAOTAI_MEDIA_INVALID);
    assert(a->sample(&state, pixels, sizeof(pixels), WIDTH, 0, &result) == XIAOTAI_MEDIA_INVALID);
    assert(!state && !device.refs);

    xiaotai_media_image_grid_t grid[3];
    xiaotai_media_image_model_t *m = NULL;
    const void *out[3] = {input, input, input};
    unsigned top;
    assert(xiaotai_media_image_model_open(&m, XT_IMAGE_MODEL_SLOT, 65536U, 65536U, grid, 3) ==
           XIAOTAI_MEDIA_INVALID);
    assert(!m);
    for (malformed = 1; malformed <= 10; ++malformed) {
        assert(xiaotai_media_image_model_open(&m, XT_IMAGE_MODEL_SLOT, WIDTH, WIDTH, grid, 3) ==
               XIAOTAI_MEDIA_INVALID);
        assert(!xiaotai_media_image_model_close(&m) && !m && !device.refs);
    }
    malformed = 0;
    rollback = 2;
    assert(xiaotai_media_image_model_open(&m, XT_IMAGE_MODEL_SLOT, WIDTH, WIDTH, grid, 3) ==
           XIAOTAI_MEDIA_BUSY);
    xiaotai_media_image_model_t *pending = m;
    assert(pending && xiaotai_media_image_model_close(&m) == XIAOTAI_MEDIA_IO && pending == m);
    assert(xiaotai_media_image_model_run(m, pixels, sizeof(pixels), WIDTH, HEIGHT, 0, out, 3, &top) ==
           XIAOTAI_MEDIA_INVALID);
    assert(!xiaotai_media_image_model_close(&m) && !m && !rollback);
    assert(!xiaotai_media_image_model_open(&m, XT_IMAGE_MODEL_SLOT, WIDTH, WIDTH, grid, 3));
    assert(grid[0].bytes == sizeof(coarse) && grid[1].bytes == sizeof(fine) && grid[2].bytes == sizeof(medium));
    assert(xiaotai_media_image_model_run(m, pixels, sizeof(pixels)-1, WIDTH, HEIGHT, 0, out, 3, &top) ==
           XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_image_model_run(m, pixels, sizeof(pixels), WIDTH, HEIGHT, 0, out, 2, &top) ==
           XIAOTAI_MEDIA_INVALID);
    error = 2;
    assert(xiaotai_media_image_model_run(m, pixels, sizeof(pixels), WIDTH, HEIGHT, 0, out, 3, &top) ==
           XIAOTAI_MEDIA_IO);
    error = 0;
    assert(!xiaotai_media_image_model_close(&m) && !m);
}

int main(void)
{
    analysis_limits();
    xt_detector_t *m = NULL;
    xt_detection_t out[XT_DETECTIONS_MAX];
    invalid = 1;
    assert(xt_detector_open(&m) == -EPROTO && !m);
    busy = 1;
    assert(xt_detector_open(&m) == -EIO && m && device.refs == 1);
    invalid = 0;
    assert(xt_detector_open(&m) == -EBUSY && m);
    assert(xt_detector_run(m, pixels, WIDTH, HEIGHT, out) == -EBUSY);
    busy = 0;
    assert(!xt_detector_close(&m) && !m);
    assert(!xt_detector_open(&m));
    assert(xt_detector_run(m, pixels, WIDTH - 1, HEIGHT, out) == -EINVAL);
    memset(pixels, 23, sizeof(pixels));
    assert(xt_detector_run(m, pixels, WIDTH, HEIGHT, out) == 0);
    for (unsigned y = 0; y < WIDTH; ++y) {
        for (unsigned x = 0; x < PITCH; ++x) {
            int image = x < WIDTH * 3 && y >= 80 && y < 560;
            assert(input[y * PITCH + x] == (image ? 23 : 114));
        }
    }
    put(&fine[16][3 * FIELDS * 8 + FIELDS * 2], 62);
    put(&medium[30][3 * FIELDS * 30], 70);
    put(&coarse[10][3 * FIELDS * 10], 98);
    assert(xt_detector_run(m, pixels, WIDTH, HEIGHT, out) == 3);
    assert(fabsf(out[0].score - .98f) < .001f);
    assert(fabsf(out[0].x0 - (336.f - 58.f) / WIDTH) < .001f);
    assert(fabsf(out[0].y0 - (336.f - 45.f - 80.f) / HEIGHT) < .00001f);
    assert(fabsf(out[0].y1 - (336.f + 45.f - 80.f) / HEIGHT) < .00001f);
    assert(fabsf(out[1].score - .70f) < .001f);
    assert(fabsf(out[2].score - .62f) < .001f);
    coarse[10][3 * FIELDS * 10 + 6] = 99;
    medium[30][3 * FIELDS * 30 + 5] = 29;
    assert(xt_detector_run(m, pixels, WIDTH, HEIGHT, out) == 1);
    /* Predictions wholly outside the source must not displace a real box.
     * The two partially visible boxes straddle opposite edges. */
    memset(coarse, 0, sizeof(coarse));
    memset(fine, 0, sizeof(fine));
    memset(medium, 0, sizeof(medium));
    put(&coarse[0][3 * FIELDS * 10], 100);
    put(&coarse[19][3 * FIELDS * 10], 99);
    assert(!xt_detector_run(m, pixels, WIDTH, HEIGHT, out));
    put(&coarse[2][3 * FIELDS * 10], 90);
    put(&coarse[17][3 * FIELDS * 10], 85);
    assert(xt_detector_run(m, pixels, WIDTH, HEIGHT, out) == 2);
    assert(out[0].y0 == 0.f && fabsf(out[0].y1 - 45.f / HEIGHT) < .00001f);
    assert(fabsf(out[1].y0 - 435.f / HEIGHT) < .00001f && out[1].y1 == 1.f);
    /* Odd padding must use the actual top offset, not half a pixel. */
    assert(xt_detector_run(m, pixels, WIDTH, HEIGHT - 1, out) == 2);
    assert(fabsf(out[0].y1 - 45.f / (HEIGHT - 1)) < .00001f);
    error = 1;
    assert(xt_detector_run(m, pixels, WIDTH, HEIGHT, out) == -EIO);
    busy = 1;
    assert(xt_detector_close(&m) == -EIO && m);
    assert(xt_detector_run(m, pixels, WIDTH, HEIGHT, out) == -EBUSY);
    busy = 0;
    assert(!xt_detector_close(&m));
    assert(!m && device.refs == 0);
    puts("detector layout, padding, class selection, rollback and recovery OK");
    return 0;
}
