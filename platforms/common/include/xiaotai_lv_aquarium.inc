/* Shared LVGL aquarium overlay. Host provides button creation, input routing
 * and product snapshots. All coordinates are on the logical display. */
enum { AQUA_MENU_HEIGHT = 39, AQUA_MENU_IDLE_MS = 5000, XT_AQUA_CONTACT_PAD = 24 };
enum {
    AQUA_CAPTION_LINES = 3, AQUA_CAPTION_SLOTS = AQUA_CAPTION_LINES + 1,
    AQUA_CAPTION_WIDTH = 288, AQUA_CAPTION_HOLD_MS = 2400, AQUA_CAPTION_ROW_MS = 375,
};
_Static_assert(STARTER_AI_SUBTITLE_SIZE <= UINT8_MAX + 1, "Caption line offsets are bytes");

typedef struct {
    char text[STARTER_AI_SUBTITLE_SIZE];
    uint8_t ends[STARTER_AI_SUBTITLE_SIZE - 1];
    uint8_t next, count;
    uint32_t segment;
} aqua_caption_text_t;

typedef struct {
    aqua_caption_text_t previous, current;
    uint32_t row_segment[AQUA_CAPTION_SLOTS];
    uint8_t row_line[AQUA_CAPTION_SLOTS];
    unsigned first, count;
    enum { AQUA_CAPTION_STILL, AQUA_CAPTION_ENTER, AQUA_CAPTION_EXIT } motion;
    int64_t motion_ms, hold_until;
    const char *notice;
} aqua_caption_state_t;

static lv_obj_t *s_aqua_ai_button, *s_aqua_caption_window;
static lv_obj_t *s_aqua_caption_rows[AQUA_CAPTION_SLOTS];
static aqua_caption_state_t s_aqua_caption;
static void aqua_caption_clear(void)
{
    while (s_aqua_caption.count) {
        --s_aqua_caption.count;
        set_object_visible(s_aqua_caption_rows[(s_aqua_caption.first + s_aqua_caption.count) %
                                                AQUA_CAPTION_SLOTS], false);
    }
    s_aqua_caption = (aqua_caption_state_t){0};
    set_object_visible(s_aqua_caption_window, false);
}

static void aqua_caption_layout(aqua_caption_text_t *layout, const char *text)
{
    const lv_obj_t *row = s_aqua_caption_rows[0];
    const lv_font_t *font = lv_obj_get_style_text_font(row, LV_PART_MAIN);
    const lv_coord_t spacing = lv_obj_get_style_text_letter_space(row, LV_PART_MAIN);
    size_t end = 0;
    layout->count = 0;
    /* Byte offsets fit the bounded source buffer, including streaming revisions. */
    if (strlen(text) >= sizeof(layout->text)) {
        layout->text[0] = 0;
        return;
    }
    strcpy(layout->text, text);
    while (text[end]) {
        size_t step = _lv_txt_get_next_line(text + end, font, spacing, AQUA_CAPTION_WIDTH,
                                     NULL, LV_TEXT_FLAG_NONE);
        if (!step) break;
        end += step;
        layout->ends[layout->count++] = (uint8_t)end;
    }
}

static void aqua_caption_set_row(unsigned slot, const aqua_caption_text_t *layout, unsigned line)
{
    const size_t start = line ? layout->ends[line - 1] : 0;
    size_t end = layout->ends[line];
    while (end > start && (layout->text[end - 1] == '\n' || layout->text[end - 1] == '\r')) --end;
    char text[STARTER_AI_SUBTITLE_SIZE];
    memcpy(text, layout->text + start, end - start);
    text[end - start] = '\0';
    lv_obj_t *row = s_aqua_caption_rows[slot];
    if (strcmp(lv_label_get_text(row), text)) lv_label_set_text(row, text);
}

static void aqua_caption_push(aqua_caption_text_t *layout)
{
    const unsigned slot = (s_aqua_caption.first + s_aqua_caption.count++) % AQUA_CAPTION_SLOTS;
    s_aqua_caption.row_segment[slot] = layout->segment;
    s_aqua_caption.row_line[slot] = layout->next;
    aqua_caption_set_row(slot, layout, layout->next++);
    set_object_visible(s_aqua_caption_rows[slot], true);
}

static void aqua_caption_pop(void)
{
    set_object_visible(s_aqua_caption_rows[s_aqua_caption.first], false);
    s_aqua_caption.first = (s_aqua_caption.first + 1) % AQUA_CAPTION_SLOTS;
    --s_aqua_caption.count;
}

static void aqua_caption_update(uint32_t segment, const char *text, int64_t now)
{
    aqua_caption_text_t *current = &s_aqua_caption.current;
    if (!*text) {
        aqua_caption_clear();
        return;
    }
    if (current->text[0] && current->segment == segment && !strcmp(current->text, text)) return;
    if (s_aqua_caption.motion == AQUA_CAPTION_EXIT) {
        /* A fresh update must never resurrect rows that already left the clip. */
        const int64_t shifted = (now - s_aqua_caption.motion_ms) / AQUA_CAPTION_ROW_MS;
        const int64_t expired = shifted - (AQUA_CAPTION_LINES - s_aqua_caption.count);
        for (int64_t i = 0; i < expired && s_aqua_caption.count; ++i) aqua_caption_pop();
        s_aqua_caption.motion = AQUA_CAPTION_STILL;
    }

    if (!current->text[0] || current->segment != segment) {
        if (current->next < current->count) s_aqua_caption.previous = *current;
        current->segment = segment;
        current->next = 0;
    } else if (!s_aqua_caption.count && current->next == current->count) {
        current->next = 0;
    }
    if (strcmp(current->text, text)) aqua_caption_layout(current, text);
    /* Reflow a streaming revision in place. The cursor includes clipped rows,
     * so revisions cannot append a second copy of what's already played. */
    while (s_aqua_caption.count) {
        const unsigned slot = (s_aqua_caption.first + s_aqua_caption.count - 1) % AQUA_CAPTION_SLOTS;
        if (s_aqua_caption.row_segment[slot] != segment ||
            s_aqua_caption.row_line[slot] < current->count) break;
        set_object_visible(s_aqua_caption_rows[slot], false);
        --s_aqua_caption.count;
        s_aqua_caption.motion = AQUA_CAPTION_STILL;
    }
    if (current->next > current->count) current->next = current->count;
    for (unsigned i = 0; i < s_aqua_caption.count; ++i) {
        const unsigned slot = (s_aqua_caption.first + i) % AQUA_CAPTION_SLOTS;
        if (s_aqua_caption.row_segment[slot] == segment)
            aqua_caption_set_row(slot, current, s_aqua_caption.row_line[slot]);
    }
    s_aqua_caption.hold_until = now + AQUA_CAPTION_HOLD_MS;
}

static void aqua_ai_set_visible(lv_obj_t *object, bool visible)
{
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN) == visible)
        set_object_visible(object, visible);
}

static void aqua_caption_tick(int64_t now)
{
    const lv_coord_t height = lv_font_get_line_height(product_ui_font());
    int64_t elapsed = now - s_aqua_caption.motion_ms;
    if (s_aqua_caption.motion == AQUA_CAPTION_ENTER && elapsed >= AQUA_CAPTION_ROW_MS) {
        if (s_aqua_caption.count == AQUA_CAPTION_SLOTS) aqua_caption_pop();
        s_aqua_caption.motion = AQUA_CAPTION_STILL;
        s_aqua_caption.hold_until = now + AQUA_CAPTION_HOLD_MS;
    }
    if (s_aqua_caption.motion == AQUA_CAPTION_STILL && !s_aqua_caption.notice) {
        aqua_caption_text_t *next = &s_aqua_caption.previous;
        if (next->next == next->count) next = &s_aqua_caption.current;
        if (next->next < next->count) {
            aqua_caption_push(next);
            s_aqua_caption.motion = AQUA_CAPTION_ENTER;
            s_aqua_caption.motion_ms = now;
        } else if (s_aqua_caption.count && now >= s_aqua_caption.hold_until) {
            s_aqua_caption.motion = AQUA_CAPTION_EXIT;
            s_aqua_caption.motion_ms = s_aqua_caption.hold_until;
        }
    }

    elapsed = now - s_aqua_caption.motion_ms;
    lv_coord_t y = (AQUA_CAPTION_LINES - (int)s_aqua_caption.count) * height;
    if (s_aqua_caption.motion == AQUA_CAPTION_ENTER) {
        y += height - (lv_coord_t)(elapsed * height / AQUA_CAPTION_ROW_MS);
    } else if (s_aqua_caption.motion == AQUA_CAPTION_EXIT) {
        if (elapsed >= AQUA_CAPTION_LINES * AQUA_CAPTION_ROW_MS) {
            while (s_aqua_caption.count) aqua_caption_pop();
            s_aqua_caption.motion = AQUA_CAPTION_STILL;
        } else {
            y -= (lv_coord_t)(elapsed * height / AQUA_CAPTION_ROW_MS);
        }
    }
    for (unsigned i = 0; i < s_aqua_caption.count; ++i, y += height) {
        lv_obj_t *row = s_aqua_caption_rows[(s_aqua_caption.first + i) % AQUA_CAPTION_SLOTS];
        if (lv_obj_get_y(row) != y) lv_obj_set_y(row, y);
    }
    aqua_ai_set_visible(s_aqua_caption_window, s_aqua_caption.count > 0);
}


static void xt_aqua_build_captions(lv_obj_t *screen)
{
    s_aqua_caption_window = lv_obj_create(screen);
    lv_obj_remove_style_all(s_aqua_caption_window);
    lv_obj_clear_flag(s_aqua_caption_window, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_coord_t caption_height = AQUA_CAPTION_LINES * lv_font_get_line_height(product_ui_font());
    lv_obj_set_pos(s_aqua_caption_window, 12, 226 - caption_height);
    lv_obj_set_size(s_aqua_caption_window, 296, caption_height);
    set_object_visible(s_aqua_caption_window, false);
    for (unsigned i = 0; i < AQUA_CAPTION_SLOTS; ++i) {
        lv_obj_t *row = make_label(s_aqua_caption_window, "", 4, 0, AQUA_CAPTION_WIDTH,
                                   lv_color_hex(0xf2f7fb));
        s_aqua_caption_rows[i] = row;
        lv_obj_set_height(row, caption_height / AQUA_CAPTION_LINES);
        lv_label_set_long_mode(row, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(row, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x071727), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_80, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        set_object_visible(row, false);
    }
}

static lv_obj_t *xt_aqua_menu(lv_obj_t *screen)
{
    lv_obj_t *s_aqua_menu=lv_obj_create(screen);
    lv_obj_remove_style_all(s_aqua_menu);
    lv_obj_set_size(s_aqua_menu,320,AQUA_MENU_HEIGHT);
    lv_obj_set_style_bg_color(s_aqua_menu,lv_color_hex(0x102732),0);
    lv_obj_set_style_bg_opa(s_aqua_menu,LV_OPA_90,0);
    lv_obj_clear_flag(s_aqua_menu,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_aqua_menu,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
    return s_aqua_menu;
}

static void aqua_header_hit_test(lv_event_t *event)
{
    lv_hit_test_info_t *hit=lv_event_get_hit_test_info(event);
    lv_area_t menu;
    lv_obj_get_coords(lv_obj_get_parent(lv_event_get_current_target(event)),&menu);
    /* Release is tested directly on the button, without the parent's clipping. */
    hit->res=hit->point->x>=menu.x1 && hit->point->x<=menu.x2 &&
             hit->point->y>=menu.y1 && hit->point->y<=menu.y2;
}

/* At x=56 the AI target begins, immediately after the back target.
 * Clamp extended release tests to the menu so y=39 still belongs to water. */
static void xt_aqua_extend(lv_obj_t *button)
{
    lv_obj_set_ext_click_area(button,6 * lv_disp_get_ver_res(lv_obj_get_disp(button)) / 240);
    lv_obj_add_flag(button,LV_OBJ_FLAG_ADV_HITTEST);
    lv_obj_add_event_cb(button,aqua_header_hit_test,LV_EVENT_HIT_TEST,NULL);
}

static lv_obj_t *xt_aqua_back(lv_obj_t *menu, product_action_t action)
{
    lv_obj_t *back=make_header_back_button(menu,action);
    lv_obj_set_pos(back,2,0);
    lv_obj_set_size(back,48,AQUA_MENU_HEIGHT);
    xt_aqua_extend(back);
    lv_obj_add_flag(back,LV_OBJ_FLAG_PRESS_LOCK);
    return back;
}

static lv_obj_t *xt_aqua_ai(lv_obj_t *menu, product_action_t action)
{
    lv_obj_t *s_aqua_ai_button=make_button(menu,"AI",62,5,68,28,action);
    xt_aqua_extend(s_aqua_ai_button);
    lv_obj_add_flag(s_aqua_ai_button,LV_OBJ_FLAG_PRESS_LOCK);
    return s_aqua_ai_button;
}

static lv_obj_t *xt_aqua_hit(lv_obj_t *screen, bool contacts)
{
    lv_obj_t *hit=lv_obj_create(screen);
    lv_obj_remove_style_all(hit);
    /* Hit boxes stop before the water. The two right-hand controls are
     * mutually exclusive and the visible button is smaller than its hit box. */
    lv_obj_set_pos(hit,contacts?222:260,0);
    lv_obj_set_size(hit,contacts?96:58,AQUA_MENU_HEIGHT);
    lv_obj_clear_flag(hit,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(hit,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK|LV_OBJ_FLAG_ADV_HITTEST);
    /* Fill the right edge and extend inward without entering the visit title. */
    lv_obj_set_ext_click_area(hit,contacts?XT_AQUA_CONTACT_PAD:10);
    return hit;
}

static lv_obj_t *xt_aqua_visual(lv_obj_t *hit, bool contacts, product_action_t action)
{
    lv_obj_t *visual=make_button(hit,contacts?"通讯录":"",contacts?20:13,5,
                                 contacts?68:32,28,action);
    lv_obj_set_style_shadow_width(visual,0,0);
    lv_obj_clear_flag(visual,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    return visual;
}

static lv_obj_t *xt_aqua_handle(lv_obj_t *screen)
{
    lv_obj_t *s_aqua_menu_handle=lv_obj_create(screen);
    lv_obj_remove_style_all(s_aqua_menu_handle);
    lv_obj_set_pos(s_aqua_menu_handle,108,0);
    lv_obj_set_size(s_aqua_menu_handle,104,AQUA_MENU_HEIGHT);
    lv_obj_clear_flag(s_aqua_menu_handle,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_aqua_menu_handle,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_t *grip=lv_obj_create(s_aqua_menu_handle);
    lv_obj_remove_style_all(grip);
    lv_obj_set_pos(grip,38,10);
    lv_obj_set_size(grip,28,4);
    set_bg(grip,lv_color_hex(0x88a7b3));
    lv_obj_set_style_radius(grip,LV_RADIUS_CIRCLE,0);
    lv_obj_clear_flag(grip,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    return s_aqua_menu_handle;
}
