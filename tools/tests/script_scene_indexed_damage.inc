/* The slot index is also its layer order. Only the display snapshot is read
 * by the draw callback. Pending slots survive a rejected presentation. */
typedef struct {
    uint64_t visible,pending,changed;
    unsigned width,height;
    script_damage_t damage;
} indexed_scene_t;

static void indexed_damage(indexed_scene_t *front,const lua_app_shape_t *old,const scene_reverse_t *next,
    const lv_area_t *viewport)
{
    front->damage.count=0;
    front->changed=0;
    if (front->width!=next->width || front->height!=next->height) {
        lv_area_t previous={viewport->x1,viewport->y1,viewport->x1+(int)front->width-1,
            viewport->y1+(int)front->height-1};
        lv_area_t bounds;
        _lv_area_join(&bounds,viewport,&previous);
        front->damage.areas[front->damage.count++]=bounds;
    }
    for (uint64_t bits=front->pending;bits;bits&=bits-1) {
        const unsigned i=__builtin_ctzll(bits);
        const uint64_t bit=UINT64_C(1)<<i;
        const bool was_visible=(front->visible&bit)!=0,visible=(next->visible&bit)!=0;
        if (was_visible==visible && (!visible || same_shape(&old[i],&next->shapes[i]))) continue;
        front->changed|=bit;
        if (was_visible) {
            const lv_area_t area=shape_area(&old[i],viewport);
            script_damage_add(&front->damage,&area,viewport);
        }
        if (visible) {
            const lv_area_t area=shape_area(&next->shapes[i],viewport);
            script_damage_add(&front->damage,&area,viewport);
        }
    }
}

static void indexed_publish(indexed_scene_t *front,lua_app_shape_t *shown,const scene_reverse_t *next)
{
    for (uint64_t bits=front->changed&next->visible;bits;bits&=bits-1) {
        const unsigned i=__builtin_ctzll(bits);
        shown[i]=next->shapes[i];
    }
    front->visible=next->visible;
    front->pending=0;
    front->width=next->width;
    front->height=next->height;
    for (unsigned i=0;i<front->damage.count;++i)
        lv_obj_invalidate_area(s_canvas,&front->damage.areas[i]);
}

typedef void (*indexed_draw_t)(void *,const lua_app_shape_t *,const lv_area_t *,const lv_area_t *);

static void indexed_draw(const indexed_scene_t *front,const lua_app_shape_t *shown,const lv_area_t *viewport,
    const lv_area_t *clip,indexed_draw_t draw,void *context)
{
    for (uint64_t bits=front->visible;bits;bits&=bits-1) {
        const lua_app_shape_t *shape=&shown[__builtin_ctzll(bits)];
        const lv_area_t area=shape_area(shape,viewport);
        lv_area_t overlap;
        if (_lv_area_intersect(&overlap,&area,clip)) draw(context,shape,&area,&overlap);
    }
}
