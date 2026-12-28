// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>

typedef struct {
    const char *key;
    const char *label;
} companion_face_t;

/* Order is the persisted home setting. Preview intents are one-based. */
static const companion_face_t companion_faces[] = {
    {"neutral", "平静"},
    {"happy", "开心"},
    {"laughing", "大笑"},
    {"funny", "逗趣"},
    {"sad", "难过"},
    {"angry", "生气"},
    {"crying", "哭泣"},
    {"loving", "爱心"},
    {"embarrassed", "害羞"},
    {"surprised", "惊讶"},
    {"shocked", "震惊"},
    {"thinking", "思考"},
    {"winking", "眨眼"},
    {"cool", "酷酷"},
    {"relaxed", "放松"},
    {"delicious", "美味"},
    {"kissy", "亲亲"},
    {"confident", "自信"},
    {"sleepy", "困倦"},
    {"silly", "调皮"},
    {"confused", "困惑"},
};

enum { COMPANION_FACE_COUNT = sizeof companion_faces / sizeof companion_faces[0] };

static inline const companion_face_t *companion_face_at(unsigned index)
{
    return index < COMPANION_FACE_COUNT ? &companion_faces[index] : NULL;
}
