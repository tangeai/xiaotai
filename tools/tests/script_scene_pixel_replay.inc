/* RGB888 reference for the solid rectangular scene. Intersect the write
 * region but calculate the rounded corners from the original primitive. */
typedef struct {
    uint64_t areas,transfer,visits,overlaps,fill;
} draw_work_t;

typedef struct {
    uint32_t *pixels;
    draw_work_t *work;
} raster_t;

static uint32_t full_pixels[LUA_APP_WIDTH*LUA_APP_HEIGHT];
static uint32_t legacy_pixels[COUNT(full_pixels)],indexed_pixels[COUNT(full_pixels)];
static uint32_t timeline_pixels[COUNT(full_pixels)];
static draw_work_t legacy_work,indexed_work;
static uint64_t different_pixels;

static void raster_rect(void *context,const lua_app_shape_t *shape,const lv_area_t *area,
    const lv_area_t *overlap)
{
    raster_t *raster=context;
    if (raster->work) {
        ++raster->work->overlaps;
        raster->work->fill+=script_damage_pixels(overlap);
    }
    const int radius=shape->rounded?lower(shape->w,shape->h)/2:0;
    for (int y=overlap->y1;y<=overlap->y2;++y) {
        uint32_t *row=raster->pixels+y*LUA_APP_WIDTH;
        if (!radius) {
            for (int x=overlap->x1;x<=overlap->x2;++x) row[x]=shape->color;
            continue;
        }
        const int dy=2*upper(radius-(y-area->y1),radius-(area->y2-y))-1;
        for (int x=overlap->x1;x<=overlap->x2;++x) {
            const int dx=2*upper(radius-(x-area->x1),radius-(area->x2-x))-1;
            if (dx<=0 || dy<=0 || dx*dx+dy*dy<=4*radius*radius) row[x]=shape->color;
        }
    }
}

static void raster_clear(raster_t *raster,const lv_area_t *clip)
{
    for (int y=clip->y1;y<=clip->y2;++y)
        memset(raster->pixels+y*LUA_APP_WIDTH+clip->x1,0,(clip->x2-clip->x1+1)*sizeof(uint32_t));
}

static void compact_clip(const lua_app_frame_t *frame,const lv_area_t *viewport,const lv_area_t *clip,
    raster_t *raster)
{
    for (unsigned i=0;i<frame->count;++i) {
        const lua_app_shape_t *shape=&frame->scene[i];
        const lv_area_t area=shape_area(shape,viewport);
        lv_area_t overlap;
        if (_lv_area_intersect(&overlap,&area,clip)) raster_rect(raster,shape,&area,&overlap);
    }
}

static void pixel_compare(void)
{
    assert(!memcmp(full_pixels,legacy_pixels,sizeof(full_pixels)));
    assert(!memcmp(full_pixels,indexed_pixels,sizeof(full_pixels)));
    assert(!memcmp(full_pixels,timeline_pixels,sizeof(full_pixels)));
}

static void pixel_start(const cost_lane_t *old,const cost_lane_t *stable,const cost_lane_t *timed)
{
    legacy_work=(draw_work_t){0};
    indexed_work=(draw_work_t){0};
    different_pixels=0;
    raster_t full={full_pixels,NULL},legacy={legacy_pixels,NULL},indexed={indexed_pixels,NULL};
    raster_t timeline={timeline_pixels,NULL};
    raster_clear(&full,&canvas);
    raster_clear(&legacy,&canvas);
    raster_clear(&indexed,&canvas);
    raster_clear(&timeline,&canvas);
    compact_clip(&old->frames[old->front],&canvas,&canvas,&full);
    compact_clip(&old->frames[old->front],&canvas,&canvas,&legacy);
    indexed_draw(&stable->indexed,stable->frames[0].scene,&canvas,&canvas,raster_rect,&indexed);
    compact_clip(&timed->frames[timed->front],&canvas,&canvas,&timeline);
    pixel_compare();
}

static void pixel_frame(const cost_lane_t *old,const cost_lane_t *stable,const cost_lane_t *timed,
    const lv_area_t *old_damage,unsigned old_count,const lv_area_t *node_damage,unsigned node_count)
{
    raster_t full={full_pixels,NULL},legacy={legacy_pixels,&legacy_work},indexed={indexed_pixels,&indexed_work};
    raster_t timeline={timeline_pixels,NULL};
    const lua_app_frame_t *frame=&old->frames[old->front];
    raster_clear(&full,&canvas);
    compact_clip(frame,&canvas,&canvas,&full);
    for (size_t i=0;i<COUNT(full_pixels);++i) different_pixels+=full_pixels[i]!=legacy_pixels[i];
    for (unsigned i=0;i<old_count;++i) {
        ++legacy_work.areas;
        legacy_work.transfer+=script_damage_pixels(&old_damage[i]);
        legacy_work.visits+=frame->count;
        raster_clear(&legacy,&old_damage[i]);
        compact_clip(frame,&canvas,&old_damage[i],&legacy);
        /* The frame replay verifies the timeline's own dirty rectangles are
         * byte-for-byte identical before reaching this raster check. */
        raster_clear(&timeline,&old_damage[i]);
        compact_clip(&timed->frames[timed->front],&canvas,&old_damage[i],&timeline);
    }
    for (unsigned i=0;i<node_count;++i) {
        ++indexed_work.areas;
        indexed_work.transfer+=script_damage_pixels(&node_damage[i]);
        indexed_work.visits+=__builtin_popcountll(stable->indexed.visible);
        raster_clear(&indexed,&node_damage[i]);
        indexed_draw(&stable->indexed,stable->frames[0].scene,&canvas,&node_damage[i],raster_rect,&indexed);
    }
    pixel_compare();
}

static void pixel_report(unsigned round)
{
    assert(different_pixels && legacy_work.areas && indexed_work.areas);
    printf("pixel-parity round=%u frames=%u changed-pixels=%" PRIu64 "\n",round,COST_STEPS,different_pixels);
    const draw_work_t *work[]={&legacy_work,&indexed_work};
    for (unsigned i=0;i<COUNT(work);++i) {
        const draw_work_t *w=work[i];
        printf("screen-work lane=%s round=%u areas=%" PRIu64 " transfer-pixels=%" PRIu64
               " nodes-tested=%" PRIu64 " nodes-drawn=%" PRIu64 " fill-pixels=%" PRIu64 "\n",
               i?"indexed":"legacy",round,w->areas,w->transfer,w->visits,w->overlaps,w->fill);
    }
}

static bool pixel_covers(const indexed_scene_t *scene,int x,int y)
{
    for (unsigned i=0;i<scene->damage.count;++i) {
        const lv_area_t *r=&scene->damage.areas[i];
        if (x>=r->x1 && x<=r->x2 && y>=r->y1 && y<=r->y2) return true;
    }
    return false;
}

static void indexed_geometry(void)
{
    indexed_scene_t scene={0};
    lua_app_shape_t shown[3]={0};
    lua_app_shape_t proposed[]={
        {0,0,9,9,0x00aa00,false},
        {1,1,5,5,0x0000cc,false},
        {1,1,5,5,0xdd0000,true},
    };
    scene_reverse_t next={.shapes=proposed,.width=9,.height=9,.visible=7};
    lv_area_t viewport={0,0,8,8};
    raster_t target={indexed_pixels,NULL};
    scene.pending=7;
    indexed_damage(&scene,shown,&next,&viewport);
    indexed_publish(&scene,shown,&next);
    raster_clear(&target,&viewport);
    indexed_draw(&scene,shown,&viewport,&viewport,raster_rect,&target);
    assert(indexed_pixels[3*LUA_APP_WIDTH+3]==0xdd0000);
    assert(indexed_pixels[1*LUA_APP_WIDTH+1]==0x0000cc);

    /* A late move stays pending while an overlapping lower layer changes. */
    scene.pending=4;
    proposed[2].x=4;
    indexed_damage(&scene,shown,&next,&viewport);
    assert(scene.visible==7 && shown[2].x==1 && scene.pending==4);
    proposed[1].color=0xffcc00;
    scene.pending|=2;
    next.visible=3;
    indexed_damage(&scene,shown,&next,&viewport);
    assert(pixel_covers(&scene,1,1) && pixel_covers(&scene,5,5));
    dirty_count=0;
    indexed_publish(&scene,shown,&next);
    for (unsigned i=0;i<dirty_count;++i) {
        raster_clear(&target,&dirty[i]);
        indexed_draw(&scene,shown,&viewport,&dirty[i],raster_rect,&target);
    }
    assert(indexed_pixels[3*LUA_APP_WIDTH+3]==0xffcc00);

    next.width=6;
    next.height=6;
    viewport.x2=viewport.y2=5;
    proposed[0].w=proposed[0].h=6;
    proposed[2]=(lua_app_shape_t){4,4,2,2,0xdd0000,false};
    scene.pending=7;
    next.visible=7;
    indexed_damage(&scene,shown,&next,&viewport);
    assert(pixel_covers(&scene,8,8));
    dirty_count=0;
    indexed_publish(&scene,shown,&next);
    for (unsigned i=0;i<dirty_count;++i) {
        raster_clear(&target,&dirty[i]);
        indexed_draw(&scene,shown,&viewport,&dirty[i],raster_rect,&target);
    }
    assert(indexed_pixels[5*LUA_APP_WIDTH+5]==0xdd0000);
    assert(indexed_pixels[8*LUA_APP_WIDTH+8]==0);
}
