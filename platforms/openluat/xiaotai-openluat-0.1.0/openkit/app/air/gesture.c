/* One GT911 contact belongs to the control and context it started in.
 * LVGL can keep an old press locked after a drag, or issue a fresh
 * PRESSED event over a different button if PRESS_LOCK has been cleared.
 * Preserve the path independent of those per-widget events. */
#include "ui_internal.h"
#include "gesture.h"

static struct {
    lv_area_t span;
    uint32_t context;
    bool valid;
} touch;

/* Publishers are serialized by tirtc_ui_platform_lock. Do not take that
 * lock from a display or pointer callback. Only control changes advance it. */
static uint32_t context;
void air_action_context_changed(void)
{
    uint32_t next = __atomic_load_n(&context, __ATOMIC_RELAXED) + 1;
    __atomic_store_n(&context, next, __ATOMIC_RELEASE);
}

uint32_t air_action_context(void)
{
    return __atomic_load_n(&context, __ATOMIC_ACQUIRE);
}

bool air_touch_context_current(void)
{
    return touch.valid && touch.context == air_action_context();
}

void air_pointer_sample(int16_t x, int16_t y, bool first, bool in_canvas)
{
    if (first) {
        touch.span = (lv_area_t){x,y,x,y};
        touch.context = air_action_context();
        touch.valid = in_canvas;
        return;
    }
    if (!in_canvas) touch.valid = false;
    if (x < touch.span.x1) touch.span.x1 = x;
    if (y < touch.span.y1) touch.span.y1 = y;
    if (x > touch.span.x2) touch.span.x2 = x;
    if (y > touch.span.y2) touch.span.y2 = y;
}

bool air_touch_inside(lv_obj_t *object)
{
    if (!object || !touch.valid) return false;
    lv_area_t box;
    lv_obj_get_click_area(object, &box);
    return touch.span.x1 >= box.x1 && touch.span.y1 >= box.y1 &&
           touch.span.x2 <= box.x2 && touch.span.y2 <= box.y2;
}

void air_filter_click(lv_event_t *event)
{
    /* The active call has its own generation/phase checks. In particular,
     * an outgoing Cancel stays Cancel if the peer answers before release. */
    const bool check_context = ui_page == TIRTC_PAGE_HOME ||
        ui_page == TIRTC_PAGE_CLOCK || ui_page == TIRTC_PAGE_REMOTE ||
        ui_page == TIRTC_PAGE_CONTACT_DETAIL || ui_page == TIRTC_PAGE_MENU;
    if (!air_touch_inside(lv_event_get_current_target(event)) ||
        (check_context && !air_touch_context_current())) {
        lv_event_stop_processing(event);
    }
}
