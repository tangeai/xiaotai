"""Exercise the application rules without an NPU or camera."""
import unittest

from test_s3_product_regressions import ROOT, run_c


PROJECT = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w"


class VisionRulesTest(unittest.TestCase):
    def test_detection_sequences(self):
        run_c(r"""
#include "vision_rules.h"
#include <assert.h>
#include <math.h>

static const VisionBox upright = {0.26f, 0.20f, 0.40f, 0.72f, 0.90f};
static const VisionBox prone = {0.20f, 0.52f, 0.51f, 0.73f, 0.90f};
static const VisionBox chair = {0.22f, 0.44f, 0.43f, 0.77f, 0.90f};

static void observe(VisionRules *rules, uint64_t now, VisionBox box)
{
    vision_rules_update(rules, now, &box, 1, 0.0f);
    assert(rules->fall_score >= 0.0f && rules->fall_score <= 1.0f);
}

static void stand(VisionRules *rules, uint64_t start)
{
    for (unsigned frame = 0; frame < 3; ++frame) {
        observe(rules, start + 200 * frame, upright);
        assert(!rules->fall_suspected);
    }
}

static void stay_prone(VisionRules *rules, uint64_t start)
{
    for (unsigned frame = 0; frame < 6; ++frame)
        observe(rules, start + 200 * frame, prone);
}

static void test_flame(void)
{
    VisionRules rules;
    vision_rules_reset(&rules);
    vision_rules_update(&rules, 0, NULL, 0, 0.80f);
    vision_rules_update(&rules, 180, NULL, 0, 0.70f);
    vision_rules_update(&rules, 260, NULL, 0, NAN);
    vision_rules_update(&rules, 360, NULL, 0, 0.72f);
    vision_rules_update(&rules, 360, NULL, 0, 1.0f);
    vision_rules_update(&rules, 540, NULL, 0, 0.68f);
    assert(!rules.flame_detected);
    vision_rules_update(&rules, 720, NULL, 0, 0.61f);
    assert(rules.flame_detected && rules.flame_score == 0.61f);
    vision_rules_update(&rules, 900, NULL, 0, 0.42f);
    assert(rules.flame_detected);
    vision_rules_update(&rules, 1100, NULL, 0, 0.0f);
    assert(rules.flame_detected);
    vision_rules_update(&rules, 1401, NULL, 0, 0.0f);
    assert(!rules.flame_detected && rules.flame_score == 0.0f);
}

static void test_fall(void)
{
    VisionRules rules;
    vision_rules_reset(&rules);
    stand(&rules, 0);
    for (unsigned frame = 0; frame < 4; ++frame) {
        observe(&rules, 600 + 200 * frame, prone);
        assert(!rules.fall_suspected && rules.fall_score > 0.0f);
    }
    observe(&rules, 1400, prone);
    assert(rules.fall_suspected);
    observe(&rules, 1600, upright);
    assert(!rules.fall_suspected && rules.fall_score == 0.0f);
    stand(&rules, 1800);
    stay_prone(&rules, 2400);
    assert(rules.fall_suspected);
    vision_rules_update(&rules, 3600, NULL, 80, 0.0f);
    assert(rules.fall_suspected);
    vision_rules_update(&rules, 4200, NULL, 0, 0.0f);
    assert(!rules.fall_suspected && rules.fall_score == 0.0f);
}

static void test_nonfall(void)
{
    VisionRules rules;
    vision_rules_reset(&rules);
    stay_prone(&rules, 0);
    assert(!rules.fall_suspected && rules.fall_score == 0.0f);
    vision_rules_reset(&rules);
    stand(&rules, 0);
    for (unsigned frame = 0; frame < 6; ++frame)
        observe(&rules, 600 + 200 * frame, chair);
    assert(!rules.fall_suspected && rules.fall_score == 0.0f);
    vision_rules_reset(&rules);
    stand(&rules, 0);
    /* A person crouches, then stays low before lying horizontally. */
    for (unsigned frame = 0; frame < 6; ++frame)
        observe(&rules, 600 + 200 * frame, chair);
    stay_prone(&rules, 1800);
    assert(!rules.fall_suspected);
    vision_rules_reset(&rules);
    stand(&rules, 0);
    observe(&rules, 600, prone);
    vision_rules_update(&rules, 800, NULL, 0, 0.0f);
    stay_prone(&rules, 1000);
    assert(!rules.fall_suspected);
    vision_rules_reset(&rules);
    stand(&rules, 0);
    /* Clock restart must not link this new observation to the standing pose. */
    stay_prone(&rules, 100);
    assert(!rules.fall_suspected && rules.fall_score == 0.0f);
    vision_rules_reset(&rules);
    stand(&rules, 0);
    VisionBox clipped = prone;
    clipped.y1 = 1.0f;
    for (unsigned frame = 0; frame < 6; ++frame)
        observe(&rules, 600 + 200 * frame, clipped);
    assert(!rules.fall_suspected);
}

static void test_two_people(void)
{
    VisionRules rules;
    vision_rules_reset(&rules);
    const VisionBox other = {0.67f, 0.13f, 0.79f, 0.65f, 0.92f};
    for (unsigned frame = 0; frame < 8; ++frame) {
        VisionBox pair[] = {other, frame < 3 ? upright : prone};
        if (frame % 2) {
            VisionBox tmp = pair[0];
            pair[0] = pair[1];
            pair[1] = tmp;
        }
        vision_rules_update(&rules, 200 * frame, pair, 2, 0.0f);
        assert(rules.fall_suspected == (frame == 7));
    }
}

static void test_fall_towards_camera(void)
{
    VisionRules rules;
    vision_rules_reset(&rules);
    const VisionBox sequence[] = {
        {0.38f, 0.12f, 0.65f, 0.87f, 0.90f},
        {0.39f, 0.22f, 0.64f, 0.87f, 0.90f},
        {0.40f, 0.35f, 0.63f, 0.87f, 0.90f},
        {0.37f, 0.46f, 0.66f, 0.87f, 0.90f},
        {0.39f, 0.52f, 0.65f, 0.87f, 0.90f},
        {0.38f, 0.54f, 0.66f, 0.87f, 0.90f},
        {0.39f, 0.61f, 0.65f, 0.87f, 0.90f},
    };
    for (size_t i = 0; i < sizeof(sequence) / sizeof(sequence[0]); ++i) {
        observe(&rules, 250 * i, sequence[i]);
        assert(!rules.fall_suspected);
    }
    for (unsigned i = 7; i < 10; ++i)
        observe(&rules, 250 * i, sequence[6]);
    assert(rules.fall_suspected);
}

static void test_fall_confirmation(void)
{
    VisionRules rules;
    vision_rules_reset(&rules);
    stand(&rules, 0);
    stay_prone(&rules, 600);
    assert(rules.fall_suspected && !rules.fall_confirmed);
    observe(&rules, 1800, prone);
    assert(rules.fall_confirmed);
    observe(&rules, 2000, upright);
    assert(!rules.fall_suspected && !rules.fall_confirmed);
}

static void test_dropout_during_fall(void)
{
    const VisionBox descent = {0.25f, 0.39f, 0.47f, 0.72f, 0.85f};
    const VisionBox weak_prone = {0.20f, 0.52f, 0.51f, 0.73f, 0.32f};
    VisionRules rules;
    vision_rules_reset(&rules);
    stand(&rules, 0);
    observe(&rules, 600, descent);
    vision_rules_update(&rules, 850, NULL, 0, 0.0f);
    observe(&rules, 1100, weak_prone);
    assert(rules.fall_score > 0.0f && !rules.fall_confirmed);
    for (uint64_t now = 1350; now <= 2350; now += 500) {
        observe(&rules, now, prone);
        vision_rules_update(&rules, now + 250, NULL, 0, 0.0f);
    }
    assert(rules.fall_suspected && !rules.fall_confirmed);
    for (uint64_t now = 2850; now <= 4350; now += 250) observe(&rules, now, prone);
    assert(rules.fall_confirmed);

    vision_rules_reset(&rules);
    stand(&rules, 0);
    observe(&rules, 600, descent);
    /* A distant horizontal box that replaces a missing person must not inherit the track. */
    const VisionBox other = {0.59f, 0.52f, 0.90f, 0.73f, 0.90f};
    vision_rules_update(&rules, 850, NULL, 0, 0.0f);
    for (uint64_t now = 1100; now <= 3100; now += 250) observe(&rules, now, other);
    assert(!rules.fall_suspected && !rules.fall_confirmed);
}

int main(void)
{
    test_flame();
    test_fall();
    test_nonfall();
    test_two_people();
    test_fall_towards_camera();
    test_fall_confirmation();
    test_dropout_during_fall();
}
""", include_dirs=[PROJECT / "include"], sources=[PROJECT / "src/services/vision_rules.c"])


if __name__ == "__main__":
    unittest.main()
