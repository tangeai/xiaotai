#pragma once
#include <stdbool.h>
#include <stddef.h>

/* Renderers and pointer adapters consume the same logical rectangles. */
typedef enum {
    XT_AI, XT_CONTACTS, XT_ROOM, XT_PLAY, XT_SETTINGS, XT_DIAG, XT_DEBUG,
    XT_COPY, XT_FOLDER, XT_EXIT, XT_HELP, XT_STATUS, XT_PAUSE, XT_CLEAR,
    XT_SEND, XT_EDIT, XT_OLDER, XT_NEWER, XT_CONTROLS
} xt_control_t;

typedef struct {
    int x, y, w, h;
    xt_control_t id;
    const char *title;
} xt_button_t;

static const xt_button_t xt_menu[] = {
    {18,42,132,42,XT_AI,"AI 聊天"}, {170,42,132,42,XT_CONTACTS,"通讯录"},
    {18,94,132,42,XT_ROOM,"多人对讲"}, {170,94,132,42,XT_PLAY,"玩一玩"},
    {18,146,132,42,XT_SETTINGS,"设备设置"}, {170,146,132,42,XT_DIAG,"运行状态"},
    {18,195,284,34,XT_DEBUG,"调试信息"}
};

static inline const xt_button_t *xt_menu_at(unsigned index, bool play)
{
    for (unsigned i = 0; i < sizeof(xt_menu) / sizeof(*xt_menu); ++i) {
        if (!play && xt_menu[i].id == XT_PLAY) continue;
        if (index == 0) return &xt_menu[i];
        --index;
    }
    return NULL;
}

/* The smallest vertical gap is seven pixels. Keep a one-pixel gutter. */
enum { XT_MENU_PAD = 3, XT_DEBUG_PAD = 2 };

static inline int xt_menu_hit(int x, int y, bool play)
{
    const xt_button_t *b;
    for (unsigned i = 0; (b = xt_menu_at(i, play)) != NULL; ++i) {
        if (x >= b->x-XT_MENU_PAD && x < b->x+b->w+XT_MENU_PAD &&
            y >= b->y-XT_MENU_PAD && y < b->y+b->h+XT_MENU_PAD)
            return (int)i;
    }
    return -1;
}
