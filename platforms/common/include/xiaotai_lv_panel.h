#ifndef XIAOTAI_LV_PANEL_H
#define XIAOTAI_LV_PANEL_H

#include "lvgl.h"
#include <string.h>
#include <stdio.h>

/* Coordinates are logical 320x240. Include after the board's scaling helpers. */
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

typedef struct {
    lv_obj_t *buttons[XT_CONTROLS], *lines[5], *reply[3], *prompt, *title;
    const lv_font_t *font;
    void (*bind)(lv_obj_t *, const xt_button_t *);
} xt_panel_t;

static inline lv_obj_t *xt_label(xt_panel_t *panel, lv_obj_t *root, int x, int y, int width,
                                 const char *text, unsigned color)
{
    lv_obj_t *label = lv_label_create(root);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, width);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(label, panel->font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text(label, text);
    return label;
}

static inline void xt_clock(lv_obj_t *root, const lv_font_t *font, lv_obj_t **time, lv_obj_t **date)
{
    xt_panel_t panel = {.font=font};
    *time = xt_label(&panel,root,24,70,272,"--:--",0xFFFFFF);
    lv_obj_set_style_text_align(*time, LV_TEXT_ALIGN_CENTER, 0);
#if LV_FONT_MONTSERRAT_48
    lv_obj_set_style_text_font(*time,&lv_font_montserrat_48,0);
#endif
    *date = xt_label(&panel,root,85,121,150,"---- -- --",0x91B0BC);
    lv_obj_set_style_text_align(*date, LV_TEXT_ALIGN_CENTER, 0);
}

static inline void xt_button(xt_panel_t *panel, lv_obj_t *root, const xt_button_t *spec)
{
    lv_obj_t *button = lv_btn_create(root);
    panel->buttons[spec->id] = button;
    lv_obj_set_pos(button, spec->x, spec->y);
    lv_obj_set_size(button, spec->w, spec->h);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_radius(button, spec->h > 30 ? 12 : 6, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(spec->id == XT_SEND ? 0x12644F : 0x17313D), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x205064), LV_STATE_PRESSED);
    lv_obj_t *label = lv_label_create(button);
    lv_obj_set_style_text_font(label, panel->font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(spec->id == XT_DEBUG ? 0x72DEF8 : 0xFFFFFF), 0);
    lv_label_set_text(label, spec->title);
    lv_obj_center(label);
    panel->bind(button, spec);
}

static const xt_button_t xt_menu[] = {
    {18,42,132,42,XT_AI,"AI 聊天"}, {170,42,132,42,XT_CONTACTS,"通讯录"},
    {18,94,132,42,XT_ROOM,"多人对讲"}, {170,94,132,42,XT_PLAY,"玩一玩"},
    {18,146,132,42,XT_SETTINGS,"设备设置"}, {170,146,132,42,XT_DIAG,"运行状态"},
    {18,195,284,34,XT_DEBUG,"调试信息"}
};

static inline void xt_build_menu(xt_panel_t *panel, lv_obj_t *root, bool play)
{
    for (unsigned i=0; i<sizeof(xt_menu)/sizeof(*xt_menu); ++i)
        if (play || xt_menu[i].id != XT_PLAY) xt_button(panel, root, &xt_menu[i]);
}

static const xt_button_t xt_debug[] = {
    {84,35,64,26,XT_COPY,"复制"}, {153,35,84,26,XT_FOLDER,"目录"},
    {84,35,64,26,XT_OLDER,"上页"}, {153,35,84,26,XT_NEWER,"下页"},
    {242,35,70,26,XT_EXIT,"关闭"},
    {8,173,72,26,XT_HELP,"帮助"}, {85,173,72,26,XT_STATUS,"状态"},
    {162,173,72,26,XT_PAUSE,"暂停"}, {239,173,73,26,XT_CLEAR,"清屏"},
    {8,204,238,30,XT_EDIT,""}, {250,204,62,30,XT_SEND,"发送"}
};

static inline bool xt_visible(xt_control_t id, bool desktop)
{
    return desktop ? id != XT_OLDER && id != XT_NEWER : id != XT_COPY && id != XT_FOLDER;
}

static inline void xt_build_debug(xt_panel_t *panel, lv_obj_t *root, bool desktop)
{
    for (unsigned i=0; i<sizeof(xt_debug)/sizeof(*xt_debug); ++i)
        if (xt_visible(xt_debug[i].id, desktop)) xt_button(panel, root, &xt_debug[i]);
    panel->title = xt_label(panel, root, 8, 38, 76, "实时日志", 0x72DEF8);
    for (unsigned i=0; i<5; ++i)
        panel->lines[i] = xt_label(panel, root, 9, 63+20*i, 302, "", 0xBFE9F3);
    for (unsigned i=0; i<3; ++i)
        panel->reply[i] = xt_label(panel, root, 9, 103+20*i, 302, "", 0xFFFFFF);
    for (unsigned i=0; i<5; ++i)
        lv_label_set_long_mode(panel->lines[i], LV_LABEL_LONG_SCROLL_CIRCULAR);
    for (unsigned i=0; i<3; ++i)
        lv_label_set_long_mode(panel->reply[i], LV_LABEL_LONG_SCROLL_CIRCULAR);
    panel->prompt = lv_obj_get_child(panel->buttons[XT_EDIT], 0);
    lv_obj_set_width(panel->prompt, 224);
    lv_label_set_long_mode(panel->prompt, LV_LABEL_LONG_CLIP);
}

static inline void xt_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text)) lv_label_set_text(label, text);
}

static inline void xt_update(xt_panel_t *panel, const char *const logs[5], const char *reply,
                             const char *line, bool paused, bool history)
{
    xt_text(panel->title, paused ? "已暂停" : history ? "历史日志" : "实时日志");
    xt_text(lv_obj_get_child(panel->buttons[XT_PAUSE], 0), paused ? "继续" : "暂停");
    const unsigned rows = *reply ? 2 : 5;
    for (unsigned i=0; i<5; ++i)
        xt_text(panel->lines[i], i < rows && logs[rows-1-i] ? logs[rows-1-i] : "");
    for (unsigned i=0; i<3; ++i) {
        char part[128];
        size_t n = strcspn(reply, "\n");
        if (n >= sizeof(part)) n = sizeof(part)-1;
        while (n && ((unsigned char)reply[n] & 0xc0) == 0x80) --n;
        memcpy(part, reply, n);
        part[n] = 0;
        xt_text(panel->reply[i], part);
        reply += n;
        if (*reply == '\n') ++reply;
    }
    if (strstr(line, "wifi-set") || strstr(line, "tirtc-set") || strstr(line, "room-join"))
        line = "******";
    if (strlen(line)>22) {
        line += strlen(line)-22;
        while (((unsigned char)*line & 0xc0) == 0x80) ++line;
    }
    char prompt[40];
    snprintf(prompt, sizeof(prompt), "> %s_", line);
    xt_text(panel->prompt, prompt);
}
#endif
