// SPDX-License-Identifier: MIT
/* Model-specific preprocessing, grid ordering and detection policy. */
#include "detector.h"
#include "xiaotai/hal_tensor.h"
#include "xiaotai/port/mem.h"
#include <errno.h>
#include <math.h>
#include <string.h>

#define MODEL_SIZE 640u
#define HEADS 3u
#define VALUES 85u
#define CHANNELS (3u * VALUES)
#define CANDIDATES 64u
#define MIN_CONFIDENCE 0.30f

struct xt_detector {
    xiaotai_hal_tensor_t *handle;
    xiaotai_hal_tensor_input_t input;
    xiaotai_hal_tensor_format_t attrs[HEADS];
    unsigned index[HEADS];
    bool closing;
};

static bool matches_model(xt_detector_t *m, const xiaotai_hal_tensor_format_t formats[HEADS])
{
    const xiaotai_hal_tensor_format_t *in = &m->input.format;
    if (in->signed_bytes || in->scale != 0 || in->shape[0] != 1 ||
        in->shape[1] != MODEL_SIZE || in->shape[2] != MODEL_SIZE || in->shape[3] != 3 ||
        in->row_bytes > 1024U * 3U) return false;
    unsigned seen = 0;
    for (unsigned i = 0; i < HEADS; ++i) {
        const xiaotai_hal_tensor_format_t *f = &formats[i];
        if (!f->signed_bytes || f->shape[0] != 1 || f->shape[1] != f->shape[2] ||
            f->shape[3] != CHANNELS) return false;
        const unsigned grid = f->shape[1];
        const unsigned slot = grid == 80 ? 0 : grid == 40 ? 1 : grid == 20 ? 2 : HEADS;
        if (slot == HEADS || (seen & (1u << slot))) return false;
        seen |= 1u << slot;
        m->attrs[slot] = *f;
        m->index[slot] = i;
    }
    return true;
}

int xt_detector_close(xt_detector_t **out)
{
    if (!out || !*out) return 0;
    xt_detector_t *m = *out;
    m->closing = true;
    if (m->handle && xiaotai_hal_tensor_close(m->handle)) return -EIO;
    xiaotai_mem_free(m);
    *out = NULL;
    return 0;
}

int xt_detector_open(xt_detector_t **out)
{
    if (!out) return -EINVAL;
    if (*out) return -EBUSY;
    xt_detector_t *m = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*m));
    if (!m) return -ENOMEM;
    xiaotai_hal_tensor_format_t formats[HEADS];
    xiaotai_err_t rc = xiaotai_hal_tensor_open(XT_IMAGE_MODEL_SLOT, &m->handle,
                                               &m->input, formats, HEADS);
    if (rc || !matches_model(m, formats)) {
        if (xt_detector_close(&m)) {
            *out = m;
            return -EIO;
        }
        if (!rc) return -EPROTO;
        if (rc == XIAOTAI_ERR_NO_MEM) return -ENOMEM;
        if (rc == XIAOTAI_ERR_BUSY) return -EBUSY;
        return rc == XIAOTAI_ERR_NOT_SUPPORTED ? -ENOSYS : -EIO;
    }
    *out = m;
    return 0;
}

static float fraction(float value) {
    return fminf(fmaxf(value / MODEL_SIZE, 0.f), 1.f);
}

static float prob(const xiaotai_hal_tensor_format_t *attr, int x) {
    return ((float)x - attr->zero_point) * attr->scale;
}

static void append_candidate(xt_detection_t boxes[CANDIDATES], unsigned *count, xt_detection_t box) {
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

static void decode_head(xt_detector_t *m, const void *data, unsigned head, xt_detection_t boxes[CANDIDATES], unsigned *count) {
    /* Anchors and native packed NHWC layout for the three output scales. */
    static const unsigned anchors[HEADS][3][2] = {
        {{10, 13}, {16, 30}, {33, 23}},
        {{30, 61}, {62, 45}, {59, 119}},
        {{116, 90}, {156, 198}, {373, 326}}
    };
    const xiaotai_hal_tensor_format_t *attr = &m->attrs[head];
    unsigned grid = attr->shape[1];
    unsigned stride = MODEL_SIZE / grid;
    for (unsigned y = 0; y < grid; y++) {
        const int8_t *p = (const int8_t *)data + y * attr->row_bytes;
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
                append_candidate(boxes, count, (xt_detection_t){
                    .x0 = fraction(cx - w), .y0 = fraction(cy - h),
                    .x1 = fraction(cx + w), .y1 = fraction(cy + h),
                    .score = fminf(score, 1.f)
                });
            }
        }
    }
}

static int overlaps(xt_detection_t a, xt_detection_t b) {
    float w = fminf(a.x1, b.x1) - fmaxf(a.x0, b.x0);
    float h = fminf(a.y1, b.y1) - fmaxf(a.y0, b.y0);
    if (w <= 0.f || h <= 0.f) return 0;
    float intersection = w * h;
    float area = (a.x1 - a.x0) * (a.y1 - a.y0) + (b.x1 - b.x0) * (b.y1 - b.y0);
    return intersection > .45f * (area - intersection);
}

int xt_detector_run(xt_detector_t *m, const uint8_t *rgb, unsigned width, unsigned height,
                      xt_detection_t out[XT_DETECTIONS_MAX]) {
    if (!m || !rgb || !out || width != MODEL_SIZE || !height || height > MODEL_SIZE) return -EINVAL;
    if (m->closing) return -EBUSY;
    uint8_t *dest = m->input.data;
    size_t stride = m->input.format.row_bytes;
    unsigned top = (MODEL_SIZE - height) / 2;
    memset(dest, 114, top * stride);
    for (unsigned y = 0; y < height; y++) {
        uint8_t *row = dest + (top + y) * stride;
        memcpy(row, rgb + y * width * 3u, width * 3u);
        if (stride > width * 3u) memset(row + width * 3u, 114, stride - width * 3u);
    }
    unsigned bottom = top + height;
    memset(dest + bottom * stride, 114, (MODEL_SIZE - bottom) * stride);
    const void *outputs[HEADS];
    if (xiaotai_hal_tensor_run(m->handle, outputs, HEADS)) return -EIO;
    xt_detection_t boxes[CANDIDATES];
    unsigned found = 0;
    for (unsigned i = 0; i < HEADS; i++) decode_head(m, outputs[m->index[i]], i, boxes, &found);
    unsigned kept = 0;
    for (unsigned i = 0; i < found && kept < XT_DETECTIONS_MAX; i++) {
        unsigned j = 0;
        while (j < kept && !overlaps(out[j], boxes[i])) j++;
        if (j == kept) out[kept++] = boxes[i];
    }
    return (int)kept;
}
