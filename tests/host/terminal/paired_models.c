// SPDX-License-Identifier: MIT
/* Only the inference providers are synthetic. The real managed dispatcher,
 * descriptor validation, rollback table and analysis workers are linked. */
#include "paired_models.h"
#include "managed_parts.h"
#include "tensor_driver.h"
#include "xt_wake_profile.h"
#include <assert.h>
#include <stdatomic.h>

typedef struct {
    atomic_uint live, closed, runs, retries;
    xiaotai_tensor_desc_t outputs[3];
} Fixture;
static Fixture devices[2];
static unsigned bad;
static _Thread_local Fixture *owned;
static xiaotai_tensor_ops_t ops;
static xiaotai_chip_cap_t cap;
static uint8_t sound[XT_WAKE_FRAMES * XT_WAKE_MELS], image[640 * 640 * 3];
static int8_t embedding[XT_WAKE_OUTPUT_SIZE], empty_boxes[80 * 80 * 255];
/* Coarse anchor at (336, 336), height 90 on the padded input. */
enum { CELL = (10 * 20 + 10) * 255 };
static const int8_t coarse[20 * 20 * 255] = {
    [CELL] = 50, 50, 50, 50, 100, 98
};

static xiaotai_err_t create(unsigned slot, void **ctx, xiaotai_tensor_layout_t *layout)
{
    Fixture *f = &devices[slot];
    assert(!owned && !atomic_exchange(&f->live, 1));
    owned = f;
    *ctx = f;
    if (slot == TEST_AUDIO) {
        layout->writable = sound;
        layout->input = (xiaotai_tensor_desc_t){
            .scalar = XIAOTAI_TENSOR_I8, .shape = {1, XT_WAKE_FRAMES, XT_WAKE_MELS},
            .bytes = sizeof(sound), .scale = XT_WAKE_INPUT_SCALE, .zero_point = XT_WAKE_INPUT_ZERO};
        f->outputs[0] = (xiaotai_tensor_desc_t){
            .scalar = XIAOTAI_TENSOR_I8, .shape = {1, XT_WAKE_OUTPUT_SIZE}, .bytes = sizeof(embedding),
            .scale = XT_WAKE_OUTPUT_SCALE, .zero_point = XT_WAKE_OUTPUT_ZERO};
        layout->output_count = 1;
    } else {
        layout->writable = image;
        layout->input = (xiaotai_tensor_desc_t){
            .scalar = XIAOTAI_TENSOR_U8, .shape = {1, 640, 640, 3}, .bytes = sizeof(image)};
        for (unsigned i = 0; i < 3; ++i) {
            const unsigned n = 80U >> i;
            f->outputs[i] = (xiaotai_tensor_desc_t){
                .scalar = XIAOTAI_TENSOR_I8, .shape = {1, n, n, 255}, .bytes = n * n * 255, .scale = .01f};
        }
        layout->output_count = 3;
    }
    layout->outputs = f->outputs;
    if (bad == slot) ++f->outputs[0].bytes;
    return XIAOTAI_OK;
}

static xiaotai_err_t audio(void **ctx, xiaotai_tensor_layout_t *layout) { return create(TEST_AUDIO, ctx, layout); }
static xiaotai_err_t picture(void **ctx, xiaotai_tensor_layout_t *layout) { return create(TEST_IMAGE, ctx, layout); }

static xiaotai_err_t execute(void *ctx, const void **results)
{
    assert(owned && ctx == owned && owned != (bad < 2 ? &devices[bad] : NULL));
    if (owned == &devices[TEST_AUDIO]) results[0] = embedding;
    else {
        results[0] = results[1] = empty_boxes;
        results[2] = owned->runs ? coarse : empty_boxes;
    }
    ++owned->runs;
    return XIAOTAI_OK;
}

static void destroy(void *ctx)
{
    assert(owned && ctx == owned && atomic_exchange(&owned->live, 0));
    ++owned->closed;
    owned = NULL;
}

const xt_tensor_driver_t xt_micro_driver = {audio, execute, destroy};
const xt_tensor_driver_t xt_accelerator_driver = {picture, execute, destroy};

static xiaotai_err_t busy_close(xiaotai_tensor_t *handle)
{
    assert(owned);
    if (bad < 2 && owned == &devices[bad] && owned->retries < 4) {
        ++owned->retries;
        return XIAOTAI_ERR_BUSY;
    }
    const xiaotai_tensor_ops_t *provider = xt_tensor_cap.ops;
    return provider->close(handle);
}

static const xiaotai_chip_cap_t *lookup(uint32_t id)
{
    static const xiaotai_chip_cap_t discovery = {
        .struct_size = sizeof(discovery), .id = XIAOTAI_CHIP_DISCOVERY, .major = XIAOTAI_CHIP_API_VERSION_MAJOR,
        .minor = 6};
    if (id == XIAOTAI_CHIP_DISCOVERY) return &discovery;
    return id == XIAOTAI_CHIP_TENSOR && cap.ops ? &cap : NULL;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static xiaotai_chip_query_t query = lookup;
    static const xiaotai_board_ops_t board = {.ctx = &query};
    return &board;
}

void pair_begin(unsigned invalid)
{
    assert(!devices[0].live && !devices[1].live);
    bad = invalid;
    cap = xt_tensor_cap;
    ops = *(const xiaotai_tensor_ops_t *)cap.ops;
    ops.close = busy_close;
    cap.ops = &ops;
}

bool pair_active(unsigned i) { return devices[i].live; }
unsigned pair_closes(unsigned i) { return devices[i].closed; }
unsigned pair_runs(unsigned i) { return devices[i].runs; }
unsigned pair_retries(unsigned i) { return devices[i].retries; }
