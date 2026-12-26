// SPDX-License-Identifier: MIT
/* Exercise the real optional chip dispatcher and HAL without a model or SDK. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <pthread.h>
#include <string.h>
#include "xiaotai/hal_tensor.h"
#include "managed_parts.h"
#include "tensor_driver.h"

static uint8_t data[2][24];
static int8_t result[2][2];
static int alive[2], busy;
static bool missing;
static xiaotai_err_t open_rc, run_rc;
static xiaotai_tensor_desc_t output;
static xiaotai_tensor_layout_t layout;
static xiaotai_chip_cap_t discovery, cap;
static xiaotai_tensor_ops_t ops;

static xiaotai_err_t create(int i, void **ctx, xiaotai_tensor_layout_t *info)
{
    assert(!alive[i]);
    if (open_rc) return open_rc;
    alive[i] = 1;
    *ctx = &alive[i];
    *info = layout;
    info->writable = data[i];
    return XIAOTAI_OK;
}

static xiaotai_err_t first(void **ctx, xiaotai_tensor_layout_t *info)
{
    return create(0, ctx, info);
}

static xiaotai_err_t second(void **ctx, xiaotai_tensor_layout_t *info)
{
    return create(1, ctx, info);
}

static xiaotai_err_t execute(void *ctx, const void **outputs)
{
    int i = ctx == &alive[0] ? 0 : 1;
    assert(ctx == &alive[i] && alive[i]);
    if (run_rc) return run_rc;
    result[i][0] = (int8_t)data[i][0];
    result[i][1] = (int8_t)data[i][23];
    if (!missing) outputs[0] = result[i];
    return XIAOTAI_OK;
}

static void destroy(void *ctx)
{
    int *ref = ctx;
    assert(*ref == 1);
    --*ref;
}

const xt_tensor_driver_t xt_micro_driver = {first, execute, destroy};
const xt_tensor_driver_t xt_accelerator_driver = {second, execute, destroy};

static xiaotai_err_t close_with_retry(xiaotai_tensor_t *handle)
{
    if (busy) {
        --busy;
        return XIAOTAI_ERR_BUSY;
    }
    const xiaotai_tensor_ops_t *orig = xt_tensor_cap.ops;
    return orig->close(handle);
}

static const xiaotai_chip_cap_t *lookup(uint32_t id)
{
    return id == XIAOTAI_CHIP_DISCOVERY ? &discovery : id == XIAOTAI_CHIP_TENSOR ? &cap : NULL;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static xiaotai_chip_query_t query = lookup;
    static const xiaotai_board_ops_t board = {.ctx = &query};
    return &board;
}

static void reset(void)
{
    assert(!alive[0] && !alive[1]);
    cap = xt_tensor_cap;
    ops = *(const xiaotai_tensor_ops_t *)cap.ops;
    ops.close = close_with_retry;
    cap.ops = &ops;
    discovery = (xiaotai_chip_cap_t){
        .struct_size = sizeof(discovery), .id = XIAOTAI_CHIP_DISCOVERY,
        .major = XIAOTAI_CHIP_API_VERSION_MAJOR, .minor = 6,
    };
    output = (xiaotai_tensor_desc_t){
        .scalar = XIAOTAI_TENSOR_I8, .shape = {1, 2}, .bytes = 2, .scale = .125f, .zero_point = -1,
    };
    layout = (xiaotai_tensor_layout_t){
        .struct_size = sizeof(layout),
        .input = {.scalar = XIAOTAI_TENSOR_U8, .shape = {1, 2, 3, 3}, .pitch = 12, .bytes = 24},
        .outputs = &output, .output_count = 1, .work_used = 8, .work_capacity = 16,
    };
}

static void reject(xiaotai_err_t expected)
{
    xiaotai_hal_tensor_input_t input;
    xiaotai_hal_tensor_format_t fmt;
    xiaotai_hal_tensor_t *a = (void *)&input;
    assert(xiaotai_hal_tensor_open(0, &a, &input, &fmt, 1) == expected);
    assert(!a && !alive[0]);
    reset();
}

static void invalid_layouts(void)
{
    discovery.minor = 4;
    reject(XIAOTAI_ERR_NOT_SUPPORTED);
    discovery.minor = 5; /* Digest support does not imply tensor discovery. */
    reject(XIAOTAI_ERR_NOT_SUPPORTED);
    cap.ops_size--;
    reject(XIAOTAI_ERR_NOT_SUPPORTED);
    ops.close = NULL;
    reject(XIAOTAI_ERR_NOT_SUPPORTED);
    layout.work_used++;
    layout.work_capacity = 8;
    reject(XIAOTAI_ERR_INVALID_RESPONSE);
    layout.output_count = 0;
    reject(XIAOTAI_ERR_INVALID_RESPONSE);
    layout.output_count = 2;
    reject(XIAOTAI_ERR_NOT_SUPPORTED);
    layout.input.pitch = 8;
    reject(XIAOTAI_ERR_INVALID_SIZE);
    layout.input.shape[2] = UINT32_MAX;
    reject(XIAOTAI_ERR_INVALID_SIZE);
    layout.input.shape[1] = UINT32_MAX;
    reject(XIAOTAI_ERR_INVALID_SIZE);
    layout.input.shape[0] = 2;
    reject(XIAOTAI_ERR_INVALID_RESPONSE);
    output.pitch = 2;
    reject(XIAOTAI_ERR_INVALID_RESPONSE);
    output.shape[1] = 0;
    output.shape[2] = 2;
    reject(XIAOTAI_ERR_INVALID_RESPONSE);
    output.shape[0] = UINT32_MAX;
    reject(XIAOTAI_ERR_INVALID_SIZE);
    output.scale = NAN;
    reject(XIAOTAI_ERR_INVALID_RESPONSE);
    output.zero_point = 128;
    reject(XIAOTAI_ERR_INVALID_RESPONSE);
    output.bytes++;
    reject(XIAOTAI_ERR_INVALID_SIZE);
}

static void layout_prefix(void)
{
    struct {
        xiaotai_tensor_layout_t layout;
        uint32_t tail;
    } storage = {.tail = 0x11223344U};
    xiaotai_tensor_layout_t *view = &storage.layout;
    xiaotai_tensor_t *handle = NULL;
    view->struct_size = XIAOTAI_TENSOR_LAYOUT_V1_SIZE - 1;
    view->output_count = 33;
    assert(ops.open(0, &handle, view) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!alive[0] && !handle && view->output_count == 33);
    view->struct_size = sizeof(storage);
    view->output_count = 0;
    assert(!ops.open(0, &handle, view));
    assert(view->struct_size == sizeof(storage) && storage.tail == 0x11223344U);
    assert(!view->reserved && view->output_count == 1 && view->writable && view->outputs);
    missing = true;
    const void *slots[] = {view};
    assert(ops.run(handle, slots, 1) == XIAOTAI_ERR_INVALID_RESPONSE);
    missing = false;
    assert(!ops.close(handle) && !alive[0]);
}

static void dense_layout(void)
{
    xiaotai_hal_tensor_input_t input;
    xiaotai_hal_tensor_format_t format;
    xiaotai_hal_tensor_t *model = NULL;
    layout.input.pitch = 0;
    layout.input.bytes = 18;
    output = (xiaotai_tensor_desc_t){.scalar = XIAOTAI_TENSOR_U8, .shape = {1, 2}, .bytes = 2};
    assert(!xiaotai_hal_tensor_open(0, &model, &input, &format, 1));
    assert(input.format.row_bytes == 9 && input.format.bytes == 18);
    assert(!format.row_bytes && !format.signed_bytes && !format.zero_point && !format.scale);
    assert(!xiaotai_hal_tensor_close(model));
    output.zero_point = 1;
    reject(XIAOTAI_ERR_INVALID_RESPONSE);
    layout.reserved = 1;
    reject(XIAOTAI_ERR_INVALID_RESPONSE);
    layout.struct_size--;
    reject(XIAOTAI_ERR_INVALID_SIZE);
    output.scale = 0;
    reject(XIAOTAI_ERR_INVALID_RESPONSE);
    assert(xiaotai_hal_tensor_close(NULL) == XIAOTAI_ERR_INVALID_ARG);
}

static void *other_worker(void *arg)
{
    (void)arg;
    xiaotai_hal_tensor_input_t input;
    xiaotai_hal_tensor_format_t fmt;
    xiaotai_hal_tensor_t *model = NULL;
    /* Another worker can use a different slot, but cannot complete
     * the original worker's outstanding rollback. */
    assert(!xiaotai_hal_tensor_open(1, &model, &input, &fmt, 1));
    assert(!xiaotai_hal_tensor_close(model));
    return NULL;
}

static void lifetime(void)
{
    xiaotai_hal_tensor_input_t input, other;
    xiaotai_hal_tensor_format_t fmt;
    xiaotai_hal_tensor_t *a = NULL, *b = NULL;
    const void *values[2] = {0};
    assert(xiaotai_hal_tensor_open(0, NULL, &input, &fmt, 1) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_tensor_open(0, &a, &input, &fmt, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_tensor_open(2, &a, &input, &fmt, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_tensor_layout_t unchanged = {.struct_size = sizeof(unchanged), .output_count = 37};
    xiaotai_tensor_t *raw = (void *)&input;
    open_rc = XIAOTAI_ERR_NO_MEM;
    assert(ops.open(0, &raw, &unchanged) == open_rc);
    assert(raw == (void *)&input && unchanged.output_count == 37);
    reject(open_rc);
    open_rc = XIAOTAI_OK;
    busy = 2;
    output.bytes++;
    assert(xiaotai_hal_tensor_open(0, &a, &input, &fmt, 1) == XIAOTAI_ERR_BUSY);
    assert(!a && alive[0] && busy == 1);
    output.bytes--;
    pthread_t worker;
    busy = 0;
    assert(!pthread_create(&worker, NULL, other_worker, NULL));
    assert(!pthread_join(worker, NULL) && alive[0] && !alive[1]);
    busy = 1;
    assert(xiaotai_hal_tensor_open(0, &a, &input, &fmt, 1) == XIAOTAI_ERR_BUSY);
    assert(!a && alive[0] && !busy);
    assert(!xiaotai_hal_tensor_open(0, &a, &input, &fmt, 1));
    assert(input.format.row_bytes == 12 && input.format.bytes == 24 && !input.format.signed_bytes);
    assert(fmt.signed_bytes && fmt.scale == .125f && fmt.zero_point == -1);
    assert(input.workspace_used == 8 && input.workspace_capacity == 16);
    assert(xiaotai_hal_tensor_open(0, &b, &other, &fmt, 1) == XIAOTAI_ERR_BUSY && !b);
    assert(!xiaotai_hal_tensor_open(1, &b, &other, &fmt, 1));
    assert(input.data != other.data);
    memset(input.data, 71, 24);
    memset(other.data, 42, 24);
    assert(xiaotai_hal_tensor_run(a, values, 2) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!xiaotai_hal_tensor_run(a, values, 1));
    assert(((const int8_t *)values[0])[1] == 71);
    missing = true;
    assert(xiaotai_hal_tensor_run(a, values, 1) == XIAOTAI_ERR_INVALID_RESPONSE);
    missing = false;
    run_rc = XIAOTAI_FAIL;
    assert(xiaotai_hal_tensor_run(a, values, 1) == run_rc);
    run_rc = XIAOTAI_OK;
    busy = 1;
    assert(xiaotai_hal_tensor_close(a) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_hal_tensor_run(a, values, 1) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_hal_tensor_close(a) && !alive[0] && alive[1]);
    assert(!xiaotai_hal_tensor_run(b, values, 1));
    assert(((const int8_t *)values[0])[0] == 42);
    assert(!xiaotai_hal_tensor_close(b) && !alive[1]);
    assert(!xiaotai_hal_tensor_open(0, &a, &input, &fmt, 1));
    assert(!xiaotai_hal_tensor_close(a));
}

int main(void)
{
    reset();
    invalid_layouts();
    layout_prefix();
    dense_layout();
    lifetime();
    puts("tensor slots, validation, rollback, loans and retry OK");
    return 0;
}
