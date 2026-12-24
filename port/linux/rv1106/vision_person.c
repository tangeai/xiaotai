// SPDX-License-Identifier: MIT
#include "xiaotai/port/inference.h"
#include <errno.h>

#ifdef APP_WITH_RKNN
#include <dlfcn.h>
#include <math.h>
#include <rknn_api.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MODEL_SIZE 640u
#define HEADS 3u
#define VALUES 85u
#define CHANNELS (3u * VALUES)
#define CANDIDATES 64u
#define MIN_CONFIDENCE 0.30f

struct VisionPerson {
    void *runtime;
    __typeof__(rknn_init) *init;
    __typeof__(rknn_query) *query;
    __typeof__(rknn_create_mem) *create_mem;
    __typeof__(rknn_set_io_mem) *set_io_mem;
    __typeof__(rknn_run) *run;
    __typeof__(rknn_destroy_mem) *destroy_mem;
    __typeof__(rknn_destroy) *destroy;
    rknn_context ctx;
    rknn_tensor_mem *input, *output[HEADS];
    rknn_tensor_attr attrs[HEADS];
    unsigned input_stride;
};

void xt_port_person_close(VisionPerson *m) {
    if (!m) return;
    for (unsigned i = 0; i < HEADS; i++)
        if (m->output[i]) m->destroy_mem(m->ctx, m->output[i]);
    if (m->input) m->destroy_mem(m->ctx, m->input);
    if (m->ctx) m->destroy(m->ctx);
    if (m->runtime) dlclose(m->runtime);
    free(m);
}

static int open_runtime(VisionPerson *m) {
    m->runtime = dlopen("/oem/usr/lib/librknnmrt.so", RTLD_NOW | RTLD_LOCAL);
    if (!m->runtime) return -ENOSYS;
#define LOAD_FN(name) do { \
    m->name = (__typeof__(m->name))dlsym(m->runtime, "rknn_" #name); \
    if (!m->name) return -ENOSYS; \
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

static int configure_tensors(VisionPerson *m) {
    rknn_input_output_num io = {0};
    if (m->query(m->ctx, RKNN_QUERY_IN_OUT_NUM, &io, sizeof(io)) ||
        io.n_input != 1 || io.n_output != HEADS) return -EPROTO;
    rknn_tensor_attr in = {0};
    if (m->query(m->ctx, RKNN_QUERY_NATIVE_INPUT_ATTR, &in, sizeof(in)) ||
        in.fmt != RKNN_TENSOR_NHWC || in.n_dims != 4 || in.dims[0] != 1 ||
        in.dims[1] != MODEL_SIZE || in.dims[2] != MODEL_SIZE || in.dims[3] != 3) return -EPROTO;
    m->input_stride = in.w_stride ? in.w_stride : MODEL_SIZE;
    if (m->input_stride < MODEL_SIZE || m->input_stride > 1024u ||
        in.size_with_stride < m->input_stride * MODEL_SIZE * 3u ||
        in.size_with_stride > 3u * 1024u * 1024u) return -EPROTO;
    in.type = RKNN_TENSOR_UINT8; /* Runtime fuses input normalization/quantization. */
    m->input = m->create_mem(m->ctx, in.size_with_stride);
    if (!m->input || !m->input->virt_addr) return -ENOMEM;
    if (m->set_io_mem(m->ctx, m->input, &in)) return -EIO;
    unsigned seen = 0;
    for (unsigned i = 0; i < HEADS; i++) {
        rknn_tensor_attr attr = {.index = i};
        if (m->query(m->ctx, RKNN_QUERY_NATIVE_NHWC_OUTPUT_ATTR, &attr, sizeof(attr)) ||
            attr.fmt != RKNN_TENSOR_NHWC || attr.n_dims != 4 || attr.dims[0] != 1 ||
            attr.dims[1] != attr.dims[2] || attr.dims[3] != CHANNELS ||
            attr.type != RKNN_TENSOR_INT8 || attr.qnt_type != RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC ||
            !isfinite(attr.scale) || attr.scale <= 0 || attr.zp < -128 || attr.zp > 127) return -EPROTO;
        unsigned grid = attr.dims[1];
        unsigned head = grid == 80 ? 0 : grid == 40 ? 1 : grid == 20 ? 2 : HEADS;
        if (head == HEADS || (seen & (1u << head)) ||
            attr.size_with_stride < grid * grid * CHANNELS ||
            attr.size_with_stride > 2u * 1024u * 1024u) return -EPROTO;
        seen |= 1u << head;
        m->attrs[head] = attr;
        m->output[head] = m->create_mem(m->ctx, attr.size_with_stride);
        if (!m->output[head] || !m->output[head]->virt_addr) return -ENOMEM;
        if (m->set_io_mem(m->ctx, m->output[head], &attr)) return -EIO;
    }
    return 0;
}

int xt_port_person_open(VisionPerson **out) {
    const char *path="/userdata/tirtc/vision/yolov5.rknn";
    *out = NULL;
    if (access(path, R_OK)) return -errno;
    VisionPerson *m = calloc(1, sizeof(*m));
    if (!m) return -ENOMEM;
    int rc = open_runtime(m);
    if (!rc && m->init(&m->ctx, (void *)path, 0, RKNN_FLAG_PRIOR_LOW, NULL)) {
        m->ctx = 0;
        rc = -EIO;
    }
    if (!rc) rc = configure_tensors(m);
    if (rc) xt_port_person_close(m);
    else *out = m;
    return rc;
}

static float fraction(float value) {
    return fminf(fmaxf(value / MODEL_SIZE, 0.f), 1.f);
}

static float prob(const rknn_tensor_attr *attr, int x) {
    return ((float)x - attr->zp) * attr->scale;
}

static void append_candidate(XtPortBox boxes[CANDIDATES], unsigned *count, XtPortBox box) {
    if (box.x1 - box.x0 < .025f || box.y1 - box.y0 < .025f) return;
    unsigned index = *count;
    if (*count == CANDIDATES) {
        index--;
        if (box.score <= boxes[index].score) return;
    } else ++*count;
    while (index && box.score > boxes[index - 1].score) {
        boxes[index] = boxes[index - 1];
        index--;
    }
    boxes[index] = box;
}

static void decode_head(VisionPerson *m, unsigned head, XtPortBox boxes[CANDIDATES], unsigned *count) {
    /* Anchors and native packed NHWC layout for the Luckfox YOLOv5 demo model. */
    static const unsigned anchors[HEADS][3][2] = {
        {{10, 13}, {16, 30}, {33, 23}},
        {{30, 61}, {62, 45}, {59, 119}},
        {{116, 90}, {156, 198}, {373, 326}}
    };
    const rknn_tensor_attr *attr = &m->attrs[head];
    unsigned grid = attr->dims[1];
    unsigned stride = MODEL_SIZE / grid;
    const int8_t *p = m->output[head]->virt_addr;
    for (unsigned y = 0; y < grid; y++) {
        for (unsigned x = 0; x < grid; x++) {
            for (unsigned a = 0; a < 3; a++, p += VALUES) {
                float objectness = prob(attr, p[4]), person = prob(attr, p[5]);
                float score = objectness * person;
                if (objectness < MIN_CONFIDENCE || person <= 0.f || score < MIN_CONFIDENCE)
                    continue;
                /* COCO class zero is person. Reject boxes assigned to other classes. */
                int best = p[5];
                for (unsigned i = 6; i < VALUES; i++) if (p[i] > best) best = p[i];
                if (best > p[5]) continue;
                float cx = (prob(attr, p[0]) * 2.f - .5f + x) * stride;
                float cy = (prob(attr, p[1]) * 2.f - .5f + y) * stride;
                float w = 2.f * prob(attr, p[2]), h = 2.f * prob(attr, p[3]);
                w = w * w * anchors[head][a][0] * .5f;
                h = h * h * anchors[head][a][1] * .5f;
                append_candidate(boxes, count, (XtPortBox){
                    .x0 = fraction(cx - w), .y0 = fraction(cy - h),
                    .x1 = fraction(cx + w), .y1 = fraction(cy + h),
                    .score = fminf(score, 1.f)
                });
            }
        }
    }
}

static int overlaps(XtPortBox a, XtPortBox b) {
    float w = fminf(a.x1, b.x1) - fmaxf(a.x0, b.x0);
    float h = fminf(a.y1, b.y1) - fmaxf(a.y0, b.y0);
    if (w <= 0.f || h <= 0.f) return 0;
    float intersection = w * h;
    float area = (a.x1 - a.x0) * (a.y1 - a.y0) + (b.x1 - b.x0) * (b.y1 - b.y0);
    return intersection > .45f * (area - intersection);
}

int xt_port_person_run(VisionPerson *m, const uint8_t *rgb, unsigned width, unsigned height,
                      XtPortBox out[XT_PORT_PEOPLE]) {
    if (!m || !rgb || width != MODEL_SIZE || !height || height > MODEL_SIZE) return -EINVAL;
    uint8_t *dest = m->input->virt_addr;
    size_t stride = m->input_stride * 3u;
    unsigned top = (MODEL_SIZE - height) / 2;
    memset(dest, 114, top * stride);
    for (unsigned y = 0; y < height; y++) {
        uint8_t *row = dest + (top + y) * stride;
        memcpy(row, rgb + y * width * 3u, width * 3u);
        if (stride > width * 3u) memset(row + width * 3u, 114, stride - width * 3u);
    }
    unsigned bottom = top + height;
    memset(dest + bottom * stride, 114, (MODEL_SIZE - bottom) * stride);
    if (m->run(m->ctx, NULL)) return -EIO;
    XtPortBox boxes[CANDIDATES];
    unsigned found = 0;
    for (unsigned i = 0; i < HEADS; i++) decode_head(m, i, boxes, &found);
    unsigned kept = 0;
    for (unsigned i = 0; i < found && kept < XT_PORT_PEOPLE; i++) {
        unsigned j = 0;
        while (j < kept && !overlaps(out[j], boxes[i])) j++;
        if (j == kept) out[kept++] = boxes[i];
    }
    return (int)kept;
}
#else
int xt_port_person_open(VisionPerson **out) {
    const char *path="/userdata/tirtc/vision/yolov5.rknn";
    (void)path;
    *out = 0;
    return -ENOSYS;
}
int xt_port_person_run(VisionPerson *model, const uint8_t *rgb, unsigned width, unsigned height,
                      XtPortBox out[XT_PORT_PEOPLE]) {
    (void)model; (void)rgb; (void)width; (void)height; (void)out;
    return -ENOSYS;
}
void xt_port_person_close(VisionPerson *model) { (void)model; }
#endif
