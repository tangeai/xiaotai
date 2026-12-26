// SPDX-License-Identifier: MIT
#include "tensor_driver.h"
#include <stdbool.h>
#include <dlfcn.h>
#include <math.h>
#include <rknn_api.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { OUTPUT_LIMIT = 8 };

typedef struct {
    void *runtime;
    __typeof__(rknn_init) *init;
    __typeof__(rknn_query) *query;
    __typeof__(rknn_create_mem) *create_mem;
    __typeof__(rknn_set_io_mem) *set_io_mem;
    __typeof__(rknn_run) *run;
    __typeof__(rknn_destroy_mem) *destroy_mem;
    __typeof__(rknn_destroy) *destroy;
    rknn_context ctx;
    rknn_tensor_mem *input, *output[OUTPUT_LIMIT];
    xiaotai_tensor_desc_t formats[OUTPUT_LIMIT];
    uint32_t count;
} Accelerator;

static void destroy(void *ctx)
{
    Accelerator *m = ctx;
    if (!m) return;
    for (unsigned i = 0; i < OUTPUT_LIMIT; i++)
        if (m->output[i]) m->destroy_mem(m->ctx, m->output[i]);
    if (m->input) m->destroy_mem(m->ctx, m->input);
    if (m->ctx) m->destroy(m->ctx);
    if (m->runtime) dlclose(m->runtime);
    free(m);
}

static xiaotai_err_t load_runtime(Accelerator *m)
{
    m->runtime = dlopen("/oem/usr/lib/librknnmrt.so", RTLD_NOW | RTLD_LOCAL);
    if (!m->runtime) return XIAOTAI_ERR_NOT_SUPPORTED;
#define LOAD_FN(name) do { \
    m->name = (__typeof__(m->name))dlsym(m->runtime, "rknn_" #name); \
    if (!m->name) return XIAOTAI_ERR_NOT_SUPPORTED; \
} while (0)
    LOAD_FN(init);
    LOAD_FN(query);
    LOAD_FN(create_mem);
    LOAD_FN(set_io_mem);
    LOAD_FN(run);
    LOAD_FN(destroy_mem);
    LOAD_FN(destroy);
#undef LOAD_FN
    return 0;
}

static xiaotai_err_t map_buffer(Accelerator *m, uint32_t index, bool input,
                                 xiaotai_tensor_desc_t *format)
{
    rknn_tensor_attr attr = {.index = index};
    if (m->query(m->ctx, input ? RKNN_QUERY_NATIVE_INPUT_ATTR : RKNN_QUERY_NATIVE_NHWC_OUTPUT_ATTR,
                 &attr, sizeof(attr))) return XIAOTAI_ERR_INVALID_RESPONSE;
    if (attr.fmt != RKNN_TENSOR_NHWC || attr.n_dims != 4 || attr.dims[0] != 1 ||
        !attr.dims[1] || !attr.dims[2] || !attr.dims[3]) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (input && attr.type != RKNN_TENSOR_UINT8 && attr.type != RKNN_TENSOR_INT8)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!input && (attr.type != RKNN_TENSOR_INT8 ||
        attr.qnt_type != RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC || !isfinite(attr.scale) ||
        attr.scale <= 0 || attr.zp < INT8_MIN || attr.zp > INT8_MAX))
        return XIAOTAI_ERR_NOT_SUPPORTED;

    const uint32_t stride = attr.w_stride ? attr.w_stride : attr.dims[2];
    const uint32_t limit = (input ? 3U : 2U) * 1024U * 1024U;
    if (stride < attr.dims[2] || stride > limit / attr.dims[3] ||
        !attr.size_with_stride || attr.size_with_stride > limit) return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t pitch = stride * attr.dims[3];
    if (attr.dims[1] > attr.size_with_stride / pitch) return XIAOTAI_ERR_INVALID_SIZE;
    *format = (xiaotai_tensor_desc_t){
        .scalar = input ? XIAOTAI_TENSOR_U8 : XIAOTAI_TENSOR_I8,
        .shape = {1, attr.dims[1], attr.dims[2], attr.dims[3]},
        .pitch = pitch, .bytes = pitch * attr.dims[1],
        .zero_point = input ? 0 : attr.zp, .scale = input ? 0.f : attr.scale,
    };
    /* The runtime fuses input normalization. Allocate its complete buffer,
     * but expose only the rows that belong to the declared tensor. */
    if (input) {
        attr.type = RKNN_TENSOR_UINT8;
        attr.pass_through = 0;
    }
    rknn_tensor_mem **slot = input ? &m->input : &m->output[index];
    *slot = m->create_mem(m->ctx, attr.size_with_stride);
    if (!*slot || !(*slot)->virt_addr) return XIAOTAI_ERR_NO_MEM;
    if ((*slot)->size < attr.size_with_stride) return XIAOTAI_ERR_INVALID_SIZE;
    /* Height alignment can reserve DMA rows the producer cannot access. */
    if (input) memset((*slot)->virt_addr, 0, attr.size_with_stride);
    return m->set_io_mem(m->ctx, *slot, &attr) ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static xiaotai_err_t configure(Accelerator *m, xiaotai_tensor_layout_t *layout)
{
    rknn_input_output_num io = {0};
    if (m->query(m->ctx, RKNN_QUERY_IN_OUT_NUM, &io, sizeof(io)))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    if (io.n_input != 1 || !io.n_output || io.n_output > OUTPUT_LIMIT)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_err_t rc = map_buffer(m, 0, true, &layout->input);
    m->count = io.n_output;
    for (uint32_t i = 0; !rc && i < m->count; ++i)
        rc = map_buffer(m, i, false, &m->formats[i]);
    if (rc) return rc;
    layout->output_count = m->count;
    layout->outputs = m->formats;
    layout->writable = m->input->virt_addr;
    return XIAOTAI_OK;
}

static xiaotai_err_t create(void **out, xiaotai_tensor_layout_t *layout)
{
    if (!out || !layout) return XIAOTAI_ERR_INVALID_ARG;
    const char *path = XT_ACCELERATOR_MODEL;
    if (access(path, R_OK)) return XIAOTAI_ERR_NOT_FOUND;
    Accelerator *m = calloc(1, sizeof(*m));
    if (!m) return XIAOTAI_ERR_NO_MEM;
    xiaotai_err_t rc = load_runtime(m);
    if (!rc && m->init(&m->ctx, (void *)path, 0, RKNN_FLAG_PRIOR_LOW, NULL)) {
        m->ctx = 0;
        rc = XIAOTAI_FAIL;
    }
    if (!rc) rc = configure(m, layout);
    if (rc) destroy(m);
    else *out = m;
    return rc;
}

static xiaotai_err_t execute(void *ctx, const void **outputs)
{
    Accelerator *m = ctx;
    if (!m || !outputs) return XIAOTAI_ERR_INVALID_ARG;
    if (m->run(m->ctx, NULL)) return XIAOTAI_FAIL;
    for (uint32_t i = 0; i < m->count; ++i) outputs[i] = m->output[i]->virt_addr;
    return XIAOTAI_OK;
}

const xt_tensor_driver_t xt_accelerator_driver = {create, execute, destroy};
