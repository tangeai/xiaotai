/* LVGL 8 buffers dirty rectangles before joining them. Leave capacity for
 * other UI objects and for several script commits before a refresh. */
enum { SCRIPT_DAMAGE_LIMIT = 8 };
typedef struct {
    lv_area_t areas[SCRIPT_DAMAGE_LIMIT];
    unsigned count;
} script_damage_t;

static unsigned script_damage_pixels(const lv_area_t *a)
{
    return (unsigned)(a->x2-a->x1+1)*(unsigned)(a->y2-a->y1+1);
}

static void script_damage_add(script_damage_t *damage,const lv_area_t *input,const lv_area_t *canvas)
{
    lv_area_t area;
    if (!_lv_area_intersect(&area,input,canvas)) return;
    for (;;) {
        unsigned best=0, growth=UINT32_MAX;
        bool economical=false;
        const unsigned pixels=script_damage_pixels(&area);
        lv_area_t bounds={0};
        for (unsigned i=0;i<damage->count;++i) {
            lv_area_t joined;
            _lv_area_join(&joined,&area,&damage->areas[i]);
            const unsigned extra=script_damage_pixels(&joined)-script_damage_pixels(&damage->areas[i]);
            if (extra>=growth) continue;
            growth=extra;
            best=i;
            bounds=joined;
            economical=extra<=pixels;
        }
        if (!economical && damage->count<SCRIPT_DAMAGE_LIMIT) {
            damage->areas[damage->count++]=area;
            return;
        }
        /* Preserve both old and new pixels when merging. At the cap, pick
         * the region that adds the least transfer area. */
        area=bounds;
        damage->areas[best]=damage->areas[--damage->count];
    }
}

static void invalidate_frame_diff(const app_frame_t *old,const app_frame_t *next)
{
    /* Labels may wrap and use the canvas font. Retain their existing safe
     * redraw, leaving unused slots and struct padding out of equality. */
    if (old->text_count!=next->text_count) {
        lv_obj_invalidate(s_canvas);
        return;
    }
    for (unsigned i=0;i<next->text_count;++i) {
        if (old->texts[i].x!=next->texts[i].x || old->texts[i].y!=next->texts[i].y ||
            old->texts[i].color!=next->texts[i].color || strcmp(old->texts[i].text,next->texts[i].text)) {
            lv_obj_invalidate(s_canvas);
            return;
        }
    }
    lv_area_t canvas;
    lv_obj_get_coords(s_canvas,&canvas);
    script_damage_t damage={0};
    const unsigned count=old->count>next->count?old->count:next->count;
    for (unsigned i=0;i<count;++i) {
        if (i<old->count && i<next->count && same_shape(&old->scene[i],&next->scene[i])) continue;
        if (i<old->count) {
            const lv_area_t area=shape_area(&old->scene[i],&canvas);
            script_damage_add(&damage,&area,&canvas);
        }
        if (i<next->count) {
            const lv_area_t area=shape_area(&next->scene[i],&canvas);
            script_damage_add(&damage,&area,&canvas);
        }
    }
    for (unsigned i=0;i<damage.count;++i) lv_obj_invalidate_area(s_canvas,&damage.areas[i]);
}
