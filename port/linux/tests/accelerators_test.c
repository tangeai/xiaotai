// SPDX-License-Identifier: MIT
/* No model file or platform library. Exercise the real discovery table,
 * dispatch, adapter lifetimes, and failed-open slot recovery. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "chip_linux.h"
#include "chip_suite.h"
#include "stream_private.h"
#include "av_driver.h"
#include "scaler_driver.h"
#include "tensor_driver.h"
#include <rknn_api.h>
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const xiaotai_pcm_control_ops_t xt_linux_pcm_ops = {0};
const xiaotai_camera_control_ops_t xt_linux_camera_ops = {0};
/* No encoder attached to this accelerator-only fixture. */
const xt_av_ops_t *xt_port_av(void) { return NULL; }

int xt_port_scaler_open(xt_scaler_t **out, unsigned w, unsigned h)
{
    (void)out;
    (void)w;
    (void)h;
    return -ENOSYS;
}
int xt_port_scaler_fit(xt_scaler_t *device, const uint32_t *src, size_t n, unsigned char *dst, size_t size)
{
    (void)device;
    (void)src;
    (void)n;
    (void)dst;
    (void)size;
    return -ENOSYS;
}
void xt_port_scaler_close(xt_scaler_t *ctx) { (void)ctx; }

int inject, live_models;
static int objects;
static int input_type;

int rknn_init(rknn_context *ctx, void *data, unsigned size, int options, void *user)
{
    assert(data && !size && options == RKNN_FLAG_PRIOR_LOW && !user);
    *ctx = 1;
    ++objects;
    return 0;
}
int rknn_query(rknn_context ctx, int which, void *out, unsigned bytes)
{
    assert(ctx == 1);
    if (which == RKNN_QUERY_IN_OUT_NUM) {
        assert(bytes == sizeof(rknn_input_output_num));
        *(rknn_input_output_num *)out = (rknn_input_output_num){1,1};
        return 0;
    }
    bool input = which == RKNN_QUERY_NATIVE_INPUT_ATTR;
    assert(input || which == RKNN_QUERY_NATIVE_NHWC_OUTPUT_ATTR);
    assert(bytes == sizeof(rknn_tensor_attr));
    *(rknn_tensor_attr *)out = (rknn_tensor_attr){
        .dims={1,2,2,1}, .fmt=RKNN_TENSOR_NHWC, .n_dims=4, .w_stride=4, .size_with_stride=16,
        .type=input ? input_type : RKNN_TENSOR_INT8, .qnt_type=RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC,
        .pass_through=input, .scale=0.125f,
    };
    return 0;
}
rknn_tensor_mem *rknn_create_mem(rknn_context ctx, unsigned bytes)
{
    assert(ctx == 1 && bytes == 16);
    rknn_tensor_mem *m = malloc(sizeof(*m) + bytes);
    assert(m);
    ++objects;
    m->virt_addr = m + 1;
    m->size = inject == 9 ? bytes - 1 : bytes;
    memset(m->virt_addr, 0xa5, bytes);
    return m;
}
int rknn_set_io_mem(rknn_context ctx, rknn_tensor_mem *m, rknn_tensor_attr *a)
{
    assert(ctx == 1 && !a->pass_through);
    if (objects == 2) {
        assert(a->type == RKNN_TENSOR_UINT8);
        for (unsigned i=0; i<m->size; ++i) assert(((uint8_t *)m->virt_addr)[i] == 0);
    } else assert(objects == 3 && a->type == RKNN_TENSOR_INT8);
    return inject == 10 ? -1 : 0;
}
int rknn_run(rknn_context ctx, void *options) { assert(ctx == 1 && !options); return 0; }
int rknn_destroy_mem(rknn_context ctx, rknn_tensor_mem *m)
{
    assert(ctx == 1 && objects > 1);
    --objects;
    free(m);
    return 0;
}
int rknn_destroy(rknn_context ctx) { assert(ctx == 1 && objects == 1); --objects; return 0; }

void *__wrap_dlopen(const char *path, int mode)
{
    (void)mode;
    assert(strstr(path,"librknnmrt"));
    return &objects;
}
void *__wrap_dlsym(void *p, const char *name)
{
    assert(p == &objects);
#define EXPORT(sym) if (!strcmp(name,#sym)) return (void *)sym
    EXPORT(rknn_init);
    EXPORT(rknn_query);
    EXPORT(rknn_create_mem);
    EXPORT(rknn_set_io_mem);
    EXPORT(rknn_run);
    EXPORT(rknn_destroy_mem);
    EXPORT(rknn_destroy);
#undef EXPORT
    return NULL;
}
int __wrap_dlclose(void *p) { assert(p == &objects && !objects); return 0; }

static const xiaotai_tensor_ops_t *ops;

static void reject(uint32_t slot, int fault, xiaotai_err_t expected)
{
    inject = fault;
    xiaotai_tensor_layout_t layout = {.struct_size = sizeof(layout), .reserved = 37};
    xiaotai_tensor_t *handle = NULL;
    assert(ops->open(slot,&handle,&layout) == expected);
    assert(!handle && layout.reserved == 37 && !objects && !live_models);
}

static void success(uint32_t slot)
{
    inject = 0;
    xiaotai_tensor_layout_t layout = {.struct_size = sizeof(layout)};
    xiaotai_tensor_t *model = NULL;
    const void *buf = NULL;
    assert(!ops->open(slot,&model,&layout) && model && layout.writable && layout.output_count == 1);
    assert(layout.input.bytes == (slot ? 8u : 1u));
    memset(layout.writable, 42, layout.input.bytes);
    if (!slot) {
        inject = 5;
        assert(ops->run(model,&buf,1) == XIAOTAI_FAIL && !buf);
        inject = 0;
    }
    assert(!ops->run(model,&buf,1) && buf);
    assert(!ops->close(model) && !objects && !live_models);
}

int main(void)
{
    const xiaotai_chip_cap_t *camera = xiaotai_chip_query(XIAOTAI_CHIP_CAMERA);
    assert(camera && !(camera->features & (XIAOTAI_CAMERA_ENC_1280X720 |
                                            XIAOTAI_CAMERA_ENC_960X720 | XIAOTAI_CAMERA_ENC_720X960)));
    const xiaotai_chip_cap_t *codec = xiaotai_chip_query(XIAOTAI_CHIP_CODEC);
    const xiaotai_chip_cap_t *tensor = xiaotai_chip_query(XIAOTAI_CHIP_TENSOR);
    assert(!chip_check_cap(codec,XIAOTAI_CHIP_CODEC,1));
    assert(codec->features & XIAOTAI_CODEC_ROTATE90_COVER);
    assert(!chip_check_cap(tensor,XIAOTAI_CHIP_TENSOR,0) && tensor->limit == 2);
    ops = tensor->ops;
    xt_micro_driver.destroy(NULL);
    xt_accelerator_driver.destroy(NULL);
    for (int fault=1; fault<=4; ++fault) reject(0,fault,XIAOTAI_FAIL);
    reject(0,6,XIAOTAI_ERR_INVALID_RESPONSE);
    reject(0,7,XIAOTAI_ERR_INVALID_RESPONSE);
    reject(0,8,XIAOTAI_ERR_INVALID_SIZE);
    success(0);
    input_type = MOCK_FLOAT;
    reject(1,0,XIAOTAI_ERR_NOT_SUPPORTED);
    input_type = RKNN_TENSOR_INT8;
    reject(1,9,XIAOTAI_ERR_INVALID_SIZE);
    reject(1,10,XIAOTAI_FAIL);
    success(1);
    input_type = RKNN_TENSOR_UINT8;
    success(1);
    puts("Linux discovery, exception containment, input conversion and DMA padding passed");
    return 0;
}
