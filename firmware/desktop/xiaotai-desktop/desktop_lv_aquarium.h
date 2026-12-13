#pragma once

static void set_object_visible(lv_obj_t *obj, bool show)
{
    if (show) lv_obj_clear_flag(obj,LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(obj,LV_OBJ_FLAG_HIDDEN);
}

#define STARTER_AI_SUBTITLE_SIZE 256
#define make_button(parent,label,x,y,w,h,action) xt_page_button(parent,label,x,y,w,h,product_ui_font())
#include "xiaotai_lv_aquarium.inc"
#undef make_button
#undef STARTER_AI_SUBTITLE_SIZE

/* The desktop rebuilds its display tree each frame. Keep text and timing,
 * never a reference to a row from the preceding tree. */
static char caption_cache[AQUA_CAPTION_SLOTS][256];
static char caption_notice[256];

static void desktop_caption_reset(void)
{
    s_aqua_caption = (aqua_caption_state_t){0};
    caption_notice[0] = 0;
}

static void desktop_aqua_captions(const char *notice, const char *caption,
                                  uint32_t segment, int64_t now)
{
    xt_aqua_build_captions(lv_scr_act());
    for (unsigned i=0; i<s_aqua_caption.count; ++i) {
        unsigned slot=(s_aqua_caption.first+i)%AQUA_CAPTION_SLOTS;
        lv_label_set_text(s_aqua_caption_rows[slot],caption_cache[slot]);
        set_object_visible(s_aqua_caption_rows[slot],true);
    }
    if (!notice) notice="";
    if (strcmp(notice,caption_notice)) {
        aqua_caption_clear();
        SDL_strlcpy(caption_notice,notice,sizeof(caption_notice));
        if (*notice) {
            s_aqua_caption.notice=caption_notice;
            aqua_caption_text_t layout={0};
            aqua_caption_layout(&layout,caption_notice);
            while (layout.next<layout.count && layout.next<AQUA_CAPTION_LINES)
                aqua_caption_push(&layout);
        }
    }
    if (!*notice) aqua_caption_update(segment,caption ? caption : "",now);
    aqua_caption_tick(now);
    for (unsigned i=0; i<s_aqua_caption.count; ++i) {
        unsigned slot=(s_aqua_caption.first+i)%AQUA_CAPTION_SLOTS;
        SDL_strlcpy(caption_cache[slot],lv_label_get_text(s_aqua_caption_rows[slot]),
                    sizeof(caption_cache[slot]));
    }
}

static void desktop_aqua_hit(ui_state_t *ui, lv_obj_t *button, ui_action_t action, bool enabled)
{
    lv_area_t bounds,menu;
    lv_obj_update_layout(button);
    lv_obj_get_click_area(button,&bounds);
    lv_obj_get_coords(lv_obj_get_parent(button),&menu);
    if (_lv_area_intersect(&bounds,&bounds,&menu))
        register_hit(ui,bounds.x1,bounds.y1,lv_area_get_width(&bounds),
                     lv_area_get_height(&bounds),action,enabled);
}

static void desktop_aqua_controls(ui_state_t *ui, lv_obj_t *menu, bool active, bool enabled)
{
    lv_obj_t *back=xt_aqua_back(menu,(product_action_t)ACT_AQUARIUM_BACK);
    desktop_aqua_hit(ui,back,ACT_AQUARIUM_BACK,true);
    s_aqua_ai_button=xt_aqua_ai(menu,(product_action_t)ACT_AQUARIUM_AI);
    if (active) lv_label_set_text(lv_obj_get_child(s_aqua_ai_button,0),"结束");
    if (!enabled) lv_obj_add_state(s_aqua_ai_button,LV_STATE_DISABLED);
    desktop_aqua_hit(ui,s_aqua_ai_button,ACT_AQUARIUM_AI,enabled);
    if (!active) {
        lv_obj_t *hit=xt_aqua_hit(menu,true);
        xt_aqua_visual(hit,true,(product_action_t)ACT_AQUARIUM_CONTACTS);
        desktop_aqua_hit(ui,hit,ACT_AQUARIUM_CONTACTS,true);
    }
}

#include "xiaotai_lv_pages/visit_mic.inc"

static void desktop_visit_mic(lv_event_t *event)
{
    xt_visit_mic(event,lv_event_get_user_data(event)!=NULL);
}

static void desktop_visit_controls(ui_state_t *ui, const char *peer, bool muted)
{
    lv_obj_t *menu=xt_aqua_menu(lv_scr_act());
    lv_obj_t *back=xt_aqua_back(menu,(product_action_t)ACT_AQUARIUM_BACK);
    desktop_aqua_hit(ui,back,ACT_CALL_HANGUP,true);
    if (peer && *peer) {
        lv_obj_t *title=make_label(menu,"",56,8,194,lv_color_hex(0xe6f1f5));
        lv_label_set_long_mode(title,LV_LABEL_LONG_DOT);
        lv_obj_set_height(title,26);
        lv_label_set_text_fmt(title,"%s的鱼缸",peer);
    }
    lv_obj_t *hit=xt_aqua_hit(menu,false);
    lv_obj_t *visual=xt_aqua_visual(hit,false,(product_action_t)ACT_AI_MIC_TOGGLE);
    lv_obj_add_event_cb(visual,desktop_visit_mic,LV_EVENT_DRAW_MAIN_END,muted ? NULL : visual);
    desktop_aqua_hit(ui,hit,ACT_AI_MIC_TOGGLE,true);
}
