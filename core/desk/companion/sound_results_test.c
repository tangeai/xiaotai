// SPDX-License-Identifier: MIT
/* Exercise the actual text slicer with continuation bytes at both sides
 * of the page boundary. No allocation or transport is required. */
#include "sound_results.h"
#include <assert.h>
#include <string.h>

int main(void)
{
    char summary[202];
    memset(summary, 'x', 191);
    memcpy(summary + 191, "\xe6\xac\xb8\xf0\x9f\x8c\x8a!", 9);
    sound_row_t r = {.summary = summary, .view = {.label_count = 1}, .labels = {"noise"}};
    xiaotai_ui_sound_text_t p;
    assert(!sound_copy_text(&r, XIAOTAI_UI_SOUND_SUMMARY, 0, 0, &p));
    assert(p.next == 191 && strlen(p.text) == 191);
    assert(!sound_copy_text(&r, XIAOTAI_UI_SOUND_SUMMARY, 0, p.next, &p));
    assert(!p.next && !strcmp(p.text, summary + 191));
    xiaotai_ui_sound_text_t before = p;
    assert(sound_copy_text(&r, XIAOTAI_UI_SOUND_SUMMARY, 0, 192, &p) == XIAOTAI_ERR_INVALID_ARG);
    assert(sound_copy_text(&r, XIAOTAI_UI_SOUND_SUMMARY, 0, 200, &p) == XIAOTAI_ERR_NOT_FOUND);
    assert(sound_copy_text(&r, XIAOTAI_UI_SOUND_SUMMARY, 1, 0, &p) == XIAOTAI_ERR_INVALID_ARG);
    assert(sound_copy_text(&r, XIAOTAI_UI_SOUND_LABEL, 1, 0, &p) == XIAOTAI_ERR_NOT_FOUND);
    assert(!memcmp(&before, &p, sizeof p));
    assert(!sound_copy_text(&r, XIAOTAI_UI_SOUND_SUMMARY, 0, 199, &p));
    assert(!p.next && !p.text[0]);
    assert(!sound_copy_text(&r, XIAOTAI_UI_SOUND_UNCERTAINTY, 0, 0, &p));
    assert(!p.next && !p.text[0]);
    assert(!sound_copy_text(&r, XIAOTAI_UI_SOUND_LABEL, 0, 0, &p));
    assert(!p.next && !strcmp(p.text, "noise"));
    static char long_text[XIAOTAI_UI_SOUND_TEXT_MAX + 2U];
    memset(long_text, 'd', sizeof long_text - 1);
    r.summary = long_text;
    assert(sound_copy_text(&r, XIAOTAI_UI_SOUND_SUMMARY, 0, 0, &p) == XIAOTAI_ERR_INVALID_SIZE);
    long_text[XIAOTAI_UI_SOUND_TEXT_MAX] = 0;
    assert(!sound_copy_text(&r, XIAOTAI_UI_SOUND_SUMMARY, 0, 65534, &p));
    assert(!p.next && !strcmp(p.text, "d"));
    return 0;
}
