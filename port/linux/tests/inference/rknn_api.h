// SPDX-License-Identifier: MIT
#pragma once
/* Minimal in-process double. Token values are private to this test. */
#include <stdint.h>
enum { RKNN_QUERY_IN_OUT_NUM, RKNN_QUERY_NATIVE_INPUT_ATTR, RKNN_QUERY_NATIVE_NHWC_OUTPUT_ATTR,
       RKNN_TENSOR_NHWC, RKNN_TENSOR_INT8, RKNN_TENSOR_UINT8, RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC,
       RKNN_FLAG_PRIOR_LOW, MOCK_FLOAT };
typedef int rknn_context;
typedef struct { uint32_t n_input, n_output; } rknn_input_output_num;
typedef struct {
    uint32_t index, dims[4], fmt, n_dims, w_stride, size_with_stride;
    int type, qnt_type, zp, pass_through;
    float scale;
} rknn_tensor_attr;
typedef struct { void *virt_addr; uint32_t size; } rknn_tensor_mem;
int rknn_init(rknn_context *, void *, unsigned, int, void *);
int rknn_query(rknn_context, int, void *, unsigned);
rknn_tensor_mem *rknn_create_mem(rknn_context, unsigned);
int rknn_set_io_mem(rknn_context, rknn_tensor_mem *, rknn_tensor_attr *);
int rknn_run(rknn_context, void *);
int rknn_destroy_mem(rknn_context, rknn_tensor_mem *);
int rknn_destroy(rknn_context);
