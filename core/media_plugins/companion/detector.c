// SPDX-License-Identifier: MIT
/* Model-specific preprocessing, grid ordering and detection policy. */
#include "detector.h"
#include "xiaotai/media_analysis.h"
#include "xiaotai/port/mem.h"
#include <errno.h>
#include <stdbool.h>
#include <math.h>

#define MODEL_SIZE 640u
#define HEADS 3u
#define VALUES 85u
#define CHANNELS (3u * VALUES)
#define CANDIDATES 64u
#define MIN_CONFIDENCE 0.30f

struct xt_detector {
    xiaotai_media_image_model_t *handle;
    xiaotai_media_image_grid_t attrs[HEADS];
    unsigned index[HEADS];
    bool closing;
};

static bool matches_model(xt_detector_t *m, const xiaotai_media_image_grid_t formats[HEADS])
{
    unsigned seen = 0;
    for (unsigned i = 0; i < HEADS; ++i) {
        const xiaotai_media_image_grid_t *f = &formats[i];
        if (f->width != f->height || f->channels != CHANNELS ||
            f->width > f->row_bytes / CHANNELS || !f->row_bytes || f->height > f->bytes / f->row_bytes)
            return false;
        const unsigned grid = f->height;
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
    if (xiaotai_media_image_model_close(&m->handle)) return -EIO;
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
    xiaotai_media_image_grid_t formats[HEADS];
    xiaotai_media_status_t rc = xiaotai_media_image_model_open(
        &m->handle, XT_IMAGE_MODEL_SLOT, MODEL_SIZE, MODEL_SIZE, formats, HEADS);
    if (rc || !matches_model(m, formats)) {
        if (xt_detector_close(&m)) {
            *out = m;
            return -EIO;
        }
        if (!rc || rc == XIAOTAI_MEDIA_INVALID) return -EPROTO;
        if (rc == XIAOTAI_MEDIA_NO_MEMORY) return -ENOMEM;
        if (rc == XIAOTAI_MEDIA_BUSY) return -EBUSY;
        return rc == XIAOTAI_MEDIA_UNSUPPORTED ? -ENOSYS : -EIO;
    }
    *out = m;
    return 0;
}

static float fraction(float value, unsigned extent) {
    return fminf(fmaxf(value / extent, 0.f), 1.f);
}

static float prob(const xiaotai_media_image_grid_t *attr, int x) {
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

static void decode_head(xt_detector_t *m, const void *data, unsigned head,
                        unsigned top, unsigned height, xt_detection_t boxes[CANDIDATES], unsigned *count) {
    /* Anchors and native packed NHWC layout for the three output scales. */
    static const unsigned anchors[HEADS][3][2] = {
        {{10, 13}, {16, 30}, {33, 23}},
        {{30, 61}, {62, 45}, {59, 119}},
        {{116, 90}, {156, 198}, {373, 326}}
    };
    const xiaotai_media_image_grid_t *attr = &m->attrs[head];
    unsigned grid = attr->height;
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
                /* Convert to the source image before size filtering and NMS.
                 * A prediction wholly inside the padding clips to zero height. */
                float cy = (prob(attr, p[1]) * 2.f - .5f + y) * stride - top;
                float w = 2.f * prob(attr, p[2]), h = 2.f * prob(attr, p[3]);
                w = w * w * anchors[head][a][0] * .5f;
                h = h * h * anchors[head][a][1] * .5f;
                append_candidate(boxes, count, (xt_detection_t){
                    .x0 = fraction(cx - w, MODEL_SIZE), .y0 = fraction(cy - h, height),
                    .x1 = fraction(cx + w, MODEL_SIZE), .y1 = fraction(cy + h, height),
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
    const void *outputs[HEADS];
    unsigned top;
    if (xiaotai_media_image_model_run(m->handle, rgb, (size_t)width * height * 3U,
                                      width, height, 114, outputs, HEADS, &top)) return -EIO;
    if (top > MODEL_SIZE - height) return -EIO;
    for (unsigned i = 0; i < HEADS; ++i)
        if (!outputs[i]) return -EIO;
    xt_detection_t boxes[CANDIDATES];
    unsigned found = 0;
    for (unsigned i = 0; i < HEADS; i++) decode_head(m, outputs[m->index[i]], i, top, height, boxes, &found);
    unsigned kept = 0;
    for (unsigned i = 0; i < found && kept < XT_DETECTIONS_MAX; i++) {
        unsigned j = 0;
        while (j < kept && !overlaps(out[j], boxes[i])) j++;
        if (j == kept) out[kept++] = boxes[i];
    }
    return (int)kept;
}
