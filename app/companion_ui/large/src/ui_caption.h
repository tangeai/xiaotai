// SPDX-License-Identifier: MIT
#ifndef XT_UI_CAPTION_H
#define XT_UI_CAPTION_H
#include <stddef.h>

/* UI owner only. Render to a separate buffer, preserving the session text. */
void ui_caption_format(char *out, size_t capacity, const char *text);
#endif
