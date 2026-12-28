// SPDX-License-Identifier: MIT
#include "companion_terminal.h"
#include "companion_actions.h"
#include "companion_faces.h"
#include <errno.h>
#include <stdatomic.h>
#include <string.h>

static atomic_uint shape;

unsigned panel_expression_id(void) { return atomic_load(&shape); }

/* Only the presentation knows the names of the installed expressions.
 * Retain deployed textual keys when a different theme reorders its table. */
#define FACE_NAME "companion.expression"
#define FACE_VARIANT "companion.variant"

xiaotai_err_t panel_choices_init(void)
{
    const xiaotai_setting_t face = {
        .name = FACE_NAME, .key = "expression", .kind = XIAOTAI_SETTING_TEXT, .default_text = "neutral"};
    const xiaotai_setting_t variant = {
        .name = FACE_VARIANT, .key = "variant", .kind = XIAOTAI_SETTING_BOOL, .max = 1};
    atomic_store(&shape, 0);
    xiaotai_err_t err = xiaotai_setting_register_text(&face, XIAOTAI_SETTING_TEXT_MAX - 1);
    return err ? err : xiaotai_setting_register(&variant);
}

void panel_choices_start(void)
{
    char name[XIAOTAI_SETTING_TEXT_MAX] = {0};
    int32_t variant = 0;
    if (xiaotai_setting_get_text(FACE_NAME, name, sizeof name)) return;
    (void)xiaotai_setting_get_int(FACE_VARIANT, &variant);
    for (unsigned i = 0; i < COMPANION_FACE_COUNT; ++i) {
        if (strcmp(name, companion_faces[i].key)) continue;
        if (!i || !companion_post_action(XIAOTAI_UI_SETTING_SET, 0, i, XIAOTAI_UI_SETTING_HOME_EMOTION, NULL))
            atomic_store(&shape, (i << 1) | (variant == 1));
        return;
    }
}

const char *panel_expression_key(unsigned id)
{
    return (id >> 1) < COMPANION_FACE_COUNT ? companion_faces[id >> 1].key : NULL;
}

static void save_expression_owner(void *unused)
{
    (void)unused;
    unsigned id = atomic_load(&shape);
    const char *key = panel_expression_key(id);
    if (key && !xiaotai_setting_set_text(FACE_NAME, key)) (void)xiaotai_setting_set_int(FACE_VARIANT, id & 1U);
}

int panel_expression(const char *key, int variant)
{
    if (!key || (unsigned)variant > 1) return -EINVAL;
    for (unsigned i = 0; i < COMPANION_FACE_COUNT; ++i) {
        if (strcmp(key, companion_faces[i].key)) continue;
        int rc =
            panel_status(companion_post_action(XIAOTAI_UI_SETTING_SET, 0, i, XIAOTAI_UI_SETTING_HOME_EMOTION, NULL));
        if (!rc) {
            atomic_store(&shape, (i << 1) | (unsigned)variant);
            rc = panel_status(xiaotai_run(save_expression_owner, NULL));
        }
        return rc;
    }
    return -ENOENT;
}
