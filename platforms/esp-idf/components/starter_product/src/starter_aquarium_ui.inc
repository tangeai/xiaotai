/* LVGL adapter: fixed primitives only, never evaluates material data. */
#include "xiaotai_ai_feedback.h"

static lv_obj_t *s_aqua_canvas, *s_aqua_popup, *s_aqua_mic, *s_aqua_contacts;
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
static bool s_aqua_ai_queue_error;
static uint32_t s_aqua_caption_generation, s_aqua_caption_sequence;
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
static lv_obj_t *s_aqua_script_message;
static bool s_aqua_script_failed;
#endif
static lv_obj_t *s_aqua_menu, *s_aqua_menu_handle, *s_aqua_open_mic;
static lv_obj_t *s_aqua_prompt,*s_aqua_reject_button,*s_aqua_accept_button;
static bool s_aqua_standard_incoming, s_aqua_standard_waiting, s_aqua_standard_decision_sent;
static bool s_aqua_decision_sent;
static bool s_aqua_menu_held;
static int64_t s_aqua_menu_deadline;
enum { AQUA_MENU_HEIGHT = 39, AQUA_MENU_IDLE_MS = 5000, AQUA_TITLE_WIDTH = 194 };
static aquarium_view_t s_aqua_draw_view;
static aquarium_view_t s_aqua_latest_view;

static bool aqua_owns_ai(const starter_runtime_status_t *status)
{
    const uint32_t owner = starter_runtime_aquarium_ai_owner();
    return owner && owner == status->session_generation &&
        (status->state == STARTER_RUNTIME_AI_CONNECTING || status->state == STARTER_RUNTIME_AI_ACTIVE);
}
static void aqua_oval(lv_draw_ctx_t *draw, lv_draw_rect_dsc_t *style,
                      int x, int y, int rx, int ry, uint32_t color)
{
    lv_area_t box={x-rx,y-ry,x+rx,y+ry};
    style->radius=LV_RADIUS_CIRCLE;
    style->bg_color=lv_color_hex(color);
    lv_draw_rect(draw,style,&box);
}

#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
static uint16_t s_aqua_from[4],s_aqua_to[4];
static int64_t s_aqua_motion_ms;
static uint64_t s_aqua_grass_ms;
static bool s_aqua_interpolation_ready;

static int aqua_lerp(int from, int to, uint32_t elapsed, uint32_t duration)
{
    if (elapsed>duration) elapsed=duration;
    return from+(to-from)*(int)elapsed/(int)duration;
}

static int aqua_px(uint16_t value, int extent)
{
    return (int)((uint32_t)value*(unsigned)extent/65535U);
}

/* One turn is 65536 phase units. The interpolated quarter wave returns Q10. */
static int aqua_blade_sin(uint16_t phase)
{
    static const int16_t quarter[]={0,100,200,297,392,483,569,650,724,
                                    792,851,903,946,980,1004,1019,1024};
    unsigned quadrant=phase/16384U,offset=phase%16384U;
    if (quadrant&1U) offset=16384U-offset;
    unsigned index=offset/1024U,fraction=offset%1024U;
    int value=quarter[index];
    if (fraction) value+=(quarter[index+1]-value)*(int)fraction/1024;
    return quadrant>=2U?-value:value;
}

#include "starter_aquarium_pose.inc"

static int aqua_blade_bend(uint16_t current,uint16_t swell,int x,unsigned blade)
{
    /* Steady response of a first-order, damped blade to two weak currents.
     * The longer, softer blades bend more and turn after the short ones. */
    static const int16_t compliance[]={4300,5000,6100,5000,3800};
    static const int16_t current_lag[]={2300,3300,5200,3500,2200};
    static const int16_t swell_lag[]={1550,2300,3600,2450,1500};
    int flow=3*aqua_blade_sin((uint16_t)(current+x*54-current_lag[blade]))+
        aqua_blade_sin((uint16_t)(swell-x*43-swell_lag[blade]));
    return flow*compliance[blade]/4096;
}

static void aqua_blade_pose(int32_t points[7][2],int root_x,int root_y,
                            int length,int splay,int curve,int bend)
{
    /* The rest profile curves one way at mid-height and back near the tip.
     * The shared flow still deflects the upper sections more than the root. */
    static const uint8_t rest[]={30,45,60,75,90,100},fluid[]={4,12,27,47,69,88};
    static const int8_t profile[]={-20,-62,-56,24,65,40};
    points[0][0]=root_x*1024;points[0][1]=root_y*1024;
    int step=(length*1024+3)/6;
    for (unsigned i=0;i<6;i++) {
        uint16_t angle=(uint16_t)((splay*rest[i]+curve*profile[i]+bend*fluid[i])/100);
        points[i+1][0]=points[i][0]+step*aqua_blade_sin(angle)/1024;
        points[i+1][1]=points[i][1]-step*aqua_blade_sin((uint16_t)(angle+16384U))/1024;
    }
}

static void aqua_plant(lv_draw_ctx_t *draw, lv_draw_rect_dsc_t *style,
                       const lv_area_t *box,lv_color_t water,uint16_t id,
                       uint16_t current,uint16_t swell,bool distant,uint8_t opacity)
{
    static const uint8_t near_counts[]={2,1,0,3},far_counts[]={2,3,1,2};
    static const uint8_t heights[4][3]={{100,64,0},{86,0,0},{0,0,0},{64,96,77}};
    static const uint8_t roots[4][3]={{27,63,0},{75,0,0},{0,0,0},{17,58,82}};
    static const int16_t splay[]={-2700,1100,2800},curves[]={6200,-6400,4900};
    static const uint8_t response[]={3,0,2};
    unsigned grouping=(id-1U)&3U;
    int w=box->x2-box->x1,h=box->y2-box->y1;
    int side=id&1U?1:-1;
    unsigned count=distant?far_counts[grouping]:near_counts[grouping];
    if (!distant&&(w<12||h<16)) return;
    lv_color_t base=lv_color_mix(style->bg_color,lv_color_hex(0x173e32),124);
    style->radius=0;
    for (unsigned i=0;i<count;i++) {
        int offset=distant?5+(int)i*29+(int)grouping*3:roots[grouping][i];
        int root=box->x1+w*(side==1?offset:100-offset)/100;
        int y=box->y2-(distant?3+(int)i:(int)(id%2U)*2);
        int length=h*(distant?48+(int)((id+i*3U)%5U)*7:heights[grouping][i])/100;
        int bend=aqua_blade_bend(current,swell,root,response[i])*3/5;
        int32_t curve[7][2];
        aqua_blade_pose(curve,root,y,length,splay[i]*side,
                         curves[i]*side*(distant?2:3)/3,bend);
        lv_point_t axis[7];
        for (unsigned j=0;j<7;j++)
            axis[j]=(lv_point_t){(curve[j][0]+512)/1024,(curve[j][1]+512)/1024};
        lv_draw_line_dsc_t line;lv_draw_line_dsc_init(&line);
        line.width=1;line.opa=opacity;
        lv_color_t accent=lv_color_mix(lv_color_hex(0x65b9a1),base,142);
        lv_color_t ink=lv_color_mix(accent,water,distant?105:(i==0?217:180));
        line.color=ink;style->bg_color=ink;
        for (unsigned j=0;j<6;j++) {
            lv_point_t start=axis[j],end=axis[j+1];
            if (distant&&(j+i+grouping)%3U==1U) {
                int x=(start.x+end.x)/2,y=(start.y+end.y)/2;
                lv_area_t dot={x,y,x,y};
                lv_draw_rect(draw,style,&dot);
            } else if (start.x!=end.x||start.y!=end.y) {
                /* Eelgrass ribbons widen through the body and taper to one
                 * pixel at the pointed end. The seed/ID determines breadth. */
                line.width=distant||j>=4U?1:((id+i)%3U==0U&&j>=1U?3:2);
                lv_draw_line(draw,&line,&start,&end);
            }
        }
    }
}

static lv_area_t aqua_element_box(const lv_area_t *water,const aquarium_element_t *e)
{
    int w=water->x2-water->x1+1,h=water->y2-water->y1+1;
    int x=water->x1+aqua_px(e->x,w),y=water->y1+aqua_px(e->y,h);
    int width=LV_MAX(1,aqua_px(e->w,w));
    unsigned root=LV_MIN(65535U,(unsigned)e->y+e->h);
    int bottom=water->y1+aqua_px((uint16_t)root,h)-1;
    return (lv_area_t){x,y,x+width-1,LV_MAX(y,bottom)};
}

static lv_area_t aqua_plant_extent(const lv_area_t *box)
{
    /* The longest stem is one box height. Allow for branch reach and AA. */
    int pad=box->y2-box->y1+10;
    return (lv_area_t){box->x1-pad,box->y1-7,box->x2+pad,box->y2+2};
}

static uint64_t aqua_plant_time(uint64_t ms,uint16_t id)
{
    /* Three groups take turns updating while sampling the same slow flow. */
    unsigned offset=(id%3U)*33U;
    uint64_t step=((ms+offset)/99U)*99U;
    return step>=offset?step-offset:0;
}

static void aqua_habitat(lv_draw_ctx_t *draw,lv_draw_rect_dsc_t *style,const lv_area_t *area,
                          const aquarium_scene_t *scene,uint32_t background,uint64_t ms,uint8_t opacity)
{
    lv_color_t water=lv_color_hex(background);
    lv_color_t deep=lv_color_mix(lv_color_hex(0x071727),water,136);
    style->bg_grad.dir=LV_GRAD_DIR_VER;
    style->bg_grad.stops[0].color=lv_color_mix(lv_color_hex(0x29455e),water,29);
    style->bg_grad.stops[1].color=deep;
    lv_draw_rect(draw,style,area);
    style->bg_grad.dir=LV_GRAD_DIR_NONE;
    if (!opacity) return;
    style->bg_opa=opacity;
    const lv_area_t *clip=draw->clip_area;
    for (unsigned layer=0;layer<2;layer++) {
        for (unsigned i=0;i<scene->count;i++) {
            const aquarium_element_t *e=&scene->elements[i];
            if (e->kind!=3&&e->kind!=4) continue;
            lv_area_t box=aqua_element_box(area,e),extent=aqua_plant_extent(&box);
            if (extent.y2<clip->y1||extent.y1>clip->y2||
                extent.x2<clip->x1||extent.x1>clip->x2) continue;
            uint64_t time=aqua_plant_time(ms,e->id);
            uint16_t current=(uint16_t)((uint32_t)(time%7200U)*65536U/7200U);
            uint16_t swell=(uint16_t)((uint32_t)(time%10800U)*65536U/10800U+17000U);
            style->bg_color=lv_color_hex(e->color);
            aqua_plant(draw,style,&box,deep,e->id,current,swell,layer==0,opacity);
        }
    }
    style->bg_opa=LV_OPA_COVER;
}

enum { AQUA_CAUSTIC_MS=330, AQUA_CAUSTIC_SLOTS=2 };

static lv_area_t aqua_caustic_box(const lv_area_t *water,uint32_t seed,uint32_t step,unsigned slot)
{
    uint16_t phase=(uint16_t)(step*1090U + (seed>>(slot*12U)));
    int x=water->x1+38+(int)slot*144+(int)((seed>>(slot*7U))%48U);
    int y=water->y1+42+(int)slot*55+(int)((seed>>(slot*9U))%21U);
    x+=aqua_blade_sin(phase)*10/1024;
    y+=aqua_blade_sin((uint16_t)(phase+9600U))*4/1024;
    return (lv_area_t){x-2,y-2,x+27,y+9};
}

static unsigned aqua_caustic_count(const aquarium_view_t *view)
{
    return view->visiting?1U:AQUA_CAUSTIC_SLOTS;
}

static void aqua_caustics(lv_draw_ctx_t *draw,const lv_area_t *water,const aquarium_view_t *view,
                         uint64_t ms,uint8_t opacity)
{
    if(opacity!=LV_OPA_COVER)return;
    static const uint8_t sheen[]={22,26,33,39,42,39,33,26};
    uint32_t step=(uint32_t)(ms/AQUA_CAUSTIC_MS);
    for(unsigned i=0;i<aqua_caustic_count(view);i++){
        lv_area_t patch=aqua_caustic_box(water,view->scene.fish.seed,step,i);
        const lv_area_t *clip=draw->clip_area;
        if(patch.x2<clip->x1||patch.x1>clip->x2||patch.y2<clip->y1||patch.y1>clip->y2)continue;
        int x=patch.x1+2,y=patch.y1+2;
        int crease=(int)((step+i)%5U);
        lv_point_t line[]={{x,y+5},{x+8,y+crease},{x+16,y+3},{x+24,y+1}};
        lv_draw_line_dsc_t light;lv_draw_line_dsc_init(&light);
        light.color=lv_color_hex(0x79bbc4);light.width=1;
        light.opa=sheen[(step/2U+i*3U)%8U];
        for(unsigned j=0;j<3;j++)lv_draw_line(draw,&light,&line[j],&line[j+1]);
    }
}

typedef struct {lv_point_t centre;uint8_t opacity;} aqua_bubble_t;

static void aqua_bubble_draw(lv_draw_ctx_t *draw,lv_point_t centre,int radius,
                             uint8_t opacity,uint32_t rgb)
{
    lv_draw_rect_dsc_t style;lv_draw_rect_dsc_init(&style);
    style.bg_opa=0;style.border_width=1;style.radius=LV_RADIUS_CIRCLE;
    style.border_color=lv_color_hex(rgb);style.border_opa=opacity;
    lv_area_t box={centre.x-radius,centre.y-radius,centre.x+radius,centre.y+radius};
    lv_draw_rect(draw,&style,&box);
}

static aqua_bubble_t aqua_bottom_bubble(const lv_area_t *water,uint32_t seed,uint64_t ms,unsigned slot)
{
    unsigned interval=slot?6900U:5300U,life=slot?4300U:3400U;
    uint64_t time=ms/132U*132U+((seed>>(slot*7U))%interval);
    unsigned age=(unsigned)(time%interval);
    if(age>=life)return (aqua_bubble_t){0};
    uint32_t hash=(uint32_t)(time/interval)*2654435761U+seed+slot*1013904223U;
    int width=water->x2-water->x1-32;
    int x=water->x1+16+(int)(hash%(unsigned)LV_MAX(1,width));
    x+=aqua_blade_sin((uint16_t)((age*43000U/life)+(hash>>16)))*4/1024;
    int y=water->y2-4-(int)(age*(slot?48U:34U)/life);
    unsigned opacity=LV_MIN(96U,LV_MIN(age/4U,(life-age)/6U));
    return (aqua_bubble_t){{x,y},(uint8_t)(opacity&0xf0U)};
}

static void aqua_invalidate_bubble(lv_point_t centre,int radius)
{
    lv_area_t box={centre.x-radius,centre.y-radius,centre.x+radius,centre.y+radius};
    lv_obj_invalidate_area(s_aqua_canvas,&box);
}

static void aqua_fish_outline(lv_draw_ctx_t *draw,const aquarium_fish_t *fish,
                              int x,int y,unsigned i)
{
    const aqua_pose_t *pose=&s_aqua_pose[i];
    unsigned eaten=s_aqua_draw_view.eaten[i];
    int width=36+(int)aquarium_growth_bonus(eaten,12);
    int height=22+(int)aquarium_growth_bonus(eaten,6);
    lv_point_t points[8];
    unsigned head=0;
    for (unsigned j=0;j<8;j++) {
        int dx=aqua_px(fish->outline[j].x,width)-width/2;
        int dy=aqua_px(fish->outline[j].y,height)-height/2;
        unsigned along=(65535U-fish->outline[j].x)>>8;
        points[j]=aqua_fish_point(pose,x,y,dx,dy,along);
        if(fish->outline[j].x>fish->outline[head].x)head=j;
    }
    lv_draw_line_dsc_t line;lv_draw_line_dsc_init(&line);
    line.color=lv_color_hex(fish->color);line.width=1;
    for (unsigned j=0;j<8;j++) {
        const lv_point_t *from=&points[j],*to=&points[(j+1)%8];
        if (from->x!=to->x||from->y!=to->y) lv_draw_line(draw,&line,from,to);
    }
    lv_point_t mouth=points[head];
    if (fish->outline[head].x>45000U) {
        int head_x=aqua_px(fish->outline[head].x,width)-width/2;
        int head_y=aqua_px(fish->outline[head].y,height)-height/2;
        lv_point_t eye=aqua_fish_point(pose,x,y,head_x-6,head_y-3,0);
        lv_draw_rect_dsc_t dot;lv_draw_rect_dsc_init(&dot);
        dot.bg_opa=LV_OPA_COVER;
        aqua_oval(draw,&dot,eye.x,eye.y,0,0,fish->color);
    }
    uint8_t voice=s_aqua_draw_view.speaking[i]&0xe0U;
    if(voice&&s_aqua_draw_view.visiting){
        unsigned stride=(unsigned)(s_aqua_grass_ms/110U)%4U;
        int axis=aqua_pose_axis(pose);
        int gap=10+(int)stride*2;
        int pitch=pose->pitch/16*16;
        lv_point_t near={mouth.x+axis*(4+(int)stride)/1024,mouth.y+pitch/256-2};
        lv_point_t far={mouth.x+axis*gap/1024,mouth.y+pitch*gap/1024-7-(int)stride};
        aqua_bubble_draw(draw,near,2,voice,0x96efff);
        aqua_bubble_draw(draw,far,3,(uint8_t)(voice*2U/3U),0x96efff);
    }
}

static void aqua_fish_caption(const aquarium_view_t *view,unsigned i,char out[16])
{
    bool own=i==(view->remote_motion?1U:0U);
    const char *name=view->peer_caption[0]?view->peer_caption:"客人";
    aquarium_peer_caption(out,16,own?"我":name,"");
}

static unsigned aqua_fish_radius(const aquarium_view_t *view,unsigned i)
{
    char caption[16];
    aqua_fish_caption(view,i,caption);
    unsigned pixels=0;
    for (const unsigned char *c=(const unsigned char *)caption;*c;c++) {
        if (*c<0x80U) pixels+=12;
        else if (*c>=0xc0U) pixels+=16;
    }
    unsigned body=(36U+aquarium_growth_bonus(view->eaten[i],12))/2U+
        (view->speaking[i]>=32U?20U:2U);
    return LV_MIN(48U,LV_MAX(body,pixels/2U+2U));
}

static lv_area_t aqua_fish_extent(const lv_area_t *water,int x,int y,unsigned radius)
{
    return (lv_area_t){x-(int)radius,LV_MAX(water->y1,y-34),x+(int)radius,y+27};
}

static lv_point_t aqua_feed_position(const lv_area_t *water,aquarium_point_t point)
{
    return (lv_point_t){water->x1+aqua_px(point.x,water->x2-water->x1),
                        water->y1+aqua_px(point.y,water->y2-water->y1)};
}

static void aqua_invalidate_feed(lv_point_t point)
{
    lv_area_t extent={point.x-8,point.y-4,point.x+8,point.y+7};
    lv_obj_invalidate_area(s_aqua_canvas,&extent);
}

static uint8_t aqua_pellet_opacity(uint8_t opacity)
{
    return opacity==255U?255U:(uint8_t)(opacity&0xf0U);
}

#endif

#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
static bool aqua_script_receive(const char id[XAP_ID_SIZE], int32_t *value)
{
    return starter_runtime_aquarium_script_read(s_aqua_latest_view.visit_generation, id, value);
}

static void aqua_script_send(const char id[XAP_ID_SIZE], int32_t value)
{
    starter_runtime_aquarium_script_write(s_aqua_latest_view.visit_generation, id, value);
}

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static bool s_aqua_script_attach_tried;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static atomic_bool s_aqua_script_bootstrap_busy;
static int64_t s_aqua_script_deferred_us;
enum { AQUA_SCRIPT_BOOTSTRAP_MAX_WAIT_US=4000000 };

void starter_product_set_aquarium_bootstrap_busy(bool busy)
{
    atomic_store(&s_aqua_script_bootstrap_busy,busy);
}
#endif
#endif
#ifdef CONFIG_STARTER_LUA_APP
static void aqua_script_session(lua_app_input_t *state)
{
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    const unsigned previous_ai=state->ai_state,prev_phase=state->phase;
    const uint32_t prev_invite=state->invite,prev_session=state->session;
#endif
    state->guest = s_aqua_latest_view.remote_motion;
    state->phase = s_aqua_latest_view.phase;
    state->standard_call_role = s_aqua_latest_view.standard_role;
    state->invite = s_aqua_latest_view.approval_generation;
    state->session = s_aqua_latest_view.visit_generation;
    state->generation = state->online ? state->session : 0;
    state->mic = s_aqua_latest_view.mic_enabled;
    static char names[8][32];
    static unsigned count;
    static int64_t next_read;
    int64_t now = monotonic_ms();
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    state->capabilities = SCRIPT_HOST_RTC | SCRIPT_HOST_AUDIO | SCRIPT_HOST_EVENTS | SCRIPT_HOST_KEYS;
    if (state->lifecycle != SCRIPT_START) state->key = starter_runtime_take_script_key();
    state->capabilities |= SCRIPT_HOST_AI;
    starter_runtime_status_t runtime=starter_runtime_status_snapshot();
    state->ai_state=aqua_owns_ai(&runtime)
        ? (runtime.state==STARTER_RUNTIME_AI_ACTIVE ? 2U : 1U) : 0U;
    if (state->ai_state!=previous_ai) state->platform_event |= SCRIPT_EVENT_AI;
    unsigned own = state->guest ? 1U : 0U;
    state->local_audio = s_aqua_latest_view.speaking[own];
    state->peer_audio = s_aqua_latest_view.speaking[own ^ 1U];
    bool initialize = state->lifecycle == SCRIPT_START;
    if (initialize || state->invite != prev_invite)
        state->platform_event |= SCRIPT_EVENT_INVITE;
    if (initialize || state->session != prev_session || state->phase != prev_phase)
        state->platform_event |= SCRIPT_EVENT_SESSION;
    state->event_value = state->phase;
    if (initialize || now >= next_read) {
        char current[8][32] = {{0}};
        unsigned total;
        if (starter_runtime_aquarium_contact_names(current, &total)) {
            next_read = now + 1000;
            if (initialize || total != count || memcmp(current,names,sizeof(names))) {
                memcpy(names,current,sizeof(names));
                count = total;
                state->platform_event |= SCRIPT_EVENT_CONTACTS;
            }
        }
    }
#else
    if (now >= next_read && starter_runtime_aquarium_contact_names(names, &count))
        next_read = now + 1000;
#endif
    state->names = names;
    state->contacts = count;
}

static esp_err_t aqua_script_control(const lua_app_request_t *request)
{
    aquarium_view_t view;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    /* These host action IDs remain ABI-compatible. The firmware header now
     * submits AI directly and no longer grants a Lua audio test action. */
    if (request->action >= LUA_APP_TONE) return ESP_ERR_INVALID_STATE;
#endif
    if (!starter_runtime_aquarium_snapshot(&view)) return ESP_ERR_INVALID_STATE;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (request->action==LUA_APP_INVITE) {
        if (!s_script_visit.token || request->handle!=s_script_visit.token ||
            monotonic_ms()>s_script_visit.deadline || view.phase!=AQUARIUM_HOME)
            return ESP_ERR_INVALID_STATE;
        s_script_visit.token=0;
        return starter_runtime_aquarium_visit_target(&s_script_visit.target);
    }
    if (request->action==LUA_APP_CANCEL)
        return starter_runtime_aquarium_cancel(request->handle);
#endif
    if (request->action == LUA_APP_ACCEPT || request->action == LUA_APP_REJECT) {
        if (request->handle != view.approval_generation) return ESP_ERR_INVALID_STATE;
        return starter_runtime_aquarium_decision(request->action == LUA_APP_ACCEPT, request->handle);
    }
    if (request->handle != view.visit_generation) return ESP_ERR_INVALID_STATE;
    if (request->action == LUA_APP_LEAVE) return starter_runtime_aquarium_leave(request->handle);
    if (request->action == LUA_APP_MUTE || request->action == LUA_APP_UNMUTE)
        return starter_runtime_aquarium_set_mic(request->handle, request->action == LUA_APP_UNMUTE);
    return ESP_ERR_INVALID_ARG;
}
#endif

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static bool aqua_script_current(const lua_app_input_t *input)
{
    const aquarium_view_t *view=&s_aqua_latest_view;
    return input->session==view->visit_generation && input->invite==view->approval_generation &&
           input->phase==view->phase && input->mic==view->mic_enabled;
}
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
static esp_err_t aqua_script_offer(const char id[XAP_ID_SIZE],int32_t value,
                                    starter_aquarium_script_scope_t scope,uint64_t deadline_us)
{
    return starter_runtime_aquarium_script_offer(s_aqua_latest_view.visit_generation,id,value,scope,deadline_us);
}

static esp_err_t aqua_script_control_until(const lua_app_request_t *request,starter_aquarium_script_scope_t scope,
                                          uint64_t deadline_us)
{
    aquarium_view_t view;
    if (!starter_runtime_aquarium_snapshot(&view)) return ESP_ERR_INVALID_STATE;
    const starter_product_contact_t *target=NULL;
    starter_aquarium_action_t action;
    bool mic=false;
    switch (request->action) {
    case LUA_APP_INVITE:
        if (!s_script_visit.token || request->handle!=s_script_visit.token ||
            monotonic_ms()>s_script_visit.deadline || view.phase!=AQUARIUM_HOME)
            return ESP_ERR_INVALID_STATE;
        s_script_visit.token=0;
        target=&s_script_visit.target;
        action=STARTER_AQUARIUM_VISIT;
        break;
    case LUA_APP_ACCEPT:
    case LUA_APP_REJECT:
        if (request->handle!=view.approval_generation) return ESP_ERR_INVALID_STATE;
        action=request->action==LUA_APP_ACCEPT?STARTER_AQUARIUM_ACCEPT:STARTER_AQUARIUM_REJECT;
        break;
    case LUA_APP_CANCEL: action=STARTER_AQUARIUM_CANCEL; break;
    case LUA_APP_LEAVE:
    case LUA_APP_MUTE:
    case LUA_APP_UNMUTE:
        if (request->handle!=view.visit_generation) return ESP_ERR_INVALID_STATE;
        action=request->action==LUA_APP_LEAVE?STARTER_AQUARIUM_RETURN:STARTER_AQUARIUM_MIC;
        mic=request->action==LUA_APP_UNMUTE;
        break;
    default: return ESP_ERR_NOT_SUPPORTED;
    }
    return starter_runtime_aquarium_script_control(action,request->handle,mic,target,
                                                   scope,request->ticket,deadline_us);
}
#endif
#endif

#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
static void aqua_script_present_words(lua_app_checkpoint_t *words)
{
    /* The scene tracks always place the viewer's fish first, including while visiting. */
    enum { LOCAL_SPEECH_WORD = 59, PEER_SPEECH_WORD = 60 };
    const aquarium_view_t *view = &s_aqua_latest_view;
    const bool active = view->phase == AQUARIUM_ACTIVE && view->visit_generation;
    const unsigned own = view->remote_motion ? 1U : 0U;
    words->words[LOCAL_SPEECH_WORD] = active && view->mic_enabled ? view->speaking[own] : 0;
    words->words[PEER_SPEECH_WORD] = active ? view->speaking[own ^ 1U] : 0;
}
#endif

static const starter_script_channel_t s_aqua_script_channel = {
    .receive = aqua_script_receive,
    .send = aqua_script_send,
#ifdef CONFIG_STARTER_LUA_APP
    .session = aqua_script_session, .control = aqua_script_control,
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    .current = aqua_script_current,
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    .offer = aqua_script_offer,
    .control_until = aqua_script_control_until,
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
    .present_words = aqua_script_present_words,
#endif
#endif
#endif
#endif
};
static bool s_aqua_script_controls_ready;
#endif

#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
static void aqua_lua_draw(lv_event_t *event)
{
    (void)starter_script_draw(event);
}
#define aqua_draw aqua_lua_draw
#else
static void aqua_draw(lv_event_t *event)
{
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    if (starter_script_draw(event)) return;
#endif
    lv_draw_ctx_t *draw=lv_event_get_draw_ctx(event);lv_area_t area;
    lv_obj_get_coords(lv_event_get_target(event),&area);
    const aquarium_view_t *v=&s_aqua_draw_view;
    lv_draw_rect_dsc_t style;lv_draw_rect_dsc_init(&style);
    style.bg_opa=LV_OPA_COVER;style.border_width=0;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    /* The same UI task consumes the mailbox and draws the native habitat.
     * Keep the first paint cheap during the bounded handoff. */
    if (starter_script_waiting_for_scene()) {
        style.bg_color=lv_color_hex(0x122c3e);
        lv_draw_rect(draw,&style,&area);
        return;
    }
#endif
    aqua_habitat(draw,&style,&area,&v->scene,v->scene.background,s_aqua_grass_ms,255);
    aqua_caustics(draw,&area,v,s_aqua_grass_ms,255);
    for(unsigned i=0;i<2;i++){
        aqua_bubble_t bubble=aqua_bottom_bubble(&area,v->scene.background,s_aqua_grass_ms,i);
        if(bubble.opacity)aqua_bubble_draw(draw,bubble.centre,i?2:1,bubble.opacity,0x79a4b8);
    }
    if (v->feed_visible) {
        lv_point_t point=aqua_feed_position(&area,v->feed_point);
        int x=point.x,y=point.y;
        aqua_oval(draw,&style,x,y,3,3,0xffdf9e);
        aqua_oval(draw,&style,x-5,y+4,2,2,0xf4be76);
        aqua_oval(draw,&style,x+5,y+2,2,2,0xf4be76);
    }
    for (unsigned i=0;i<AQUARIUM_FOOD_GROUPS*AQUARIUM_FOOD_PARTICLES;i++) {
        const aquarium_pellet_t *pellet=&v->pellets[i];
        style.bg_opa=aqua_pellet_opacity(pellet->opacity);
        if (!style.bg_opa) continue;
        lv_point_t dot=aqua_feed_position(&area,pellet->point);
        aqua_oval(draw,&style,dot.x,dot.y,1+(i%3U==0),1,0xffd99c);
    }
    for (unsigned i=0;i<v->fish_count;i++) {
        int x,y;
        aqua_display_position(v,&area,i,&x,&y);
        x/=16;y/=16;
        aqua_fish_outline(draw,&v->fish[i],x,y,i);
        lv_draw_label_dsc_t label;lv_draw_label_dsc_init(&label);
        label.color=lv_color_hex(0xffffff);label.font=product_ui_font();
        label.align=LV_TEXT_ALIGN_CENTER;
        lv_area_t caption=aqua_fish_extent(&area,x,y,aqua_fish_radius(v,i));
        caption.y2=caption.y1+22;
        char text[16];aqua_fish_caption(v,i,text);
        lv_draw_label(draw,&label,&caption,text,NULL);
    }
}
#endif

static bool aqua_has_approval(const aquarium_view_t *view)
{
    return view->phase == AQUARIUM_PENDING && view->approval_generation != 0;
}

static bool aqua_handle_decision(lv_event_t *event,product_action_t action)
{
    if (action!=ACTION_AQUARIUM_REJECT&&action!=ACTION_AQUARIUM_ACCEPT) return false;
    aquarium_view_t view;
    if (!aqua_has_approval(&s_aqua_draw_view) ||
        s_aqua_decision_sent || s_page!=PAGE_AQUARIUM ||
        !starter_runtime_aquarium_snapshot(&view) ||
        view.approval_generation!=s_aqua_draw_view.approval_generation) return true;
    lv_indev_t *pointer=lv_indev_get_act();
    if (pointer&&lv_indev_get_type(pointer)==LV_INDEV_TYPE_POINTER) {
        lv_point_t release;lv_indev_get_point(pointer,&release);
        lv_area_t target;lv_obj_get_coords(lv_event_get_current_target(event),&target);
        /* Keep the pressed object through a slide, but only act on release
         * inside that same button. The gap cannot turn into an approval. */
        if (release.x<target.x1||release.x>target.x2||release.y<target.y1||release.y>target.y2)
            return true;
    }
#ifdef CONFIG_STARTER_LUA_APP
    if (starter_script_consent(action == ACTION_AQUARIUM_ACCEPT ? LUA_APP_ACCEPT : LUA_APP_REJECT,
                               view.approval_generation)) return true;
#endif
#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    if (starter_runtime_aquarium_decision(action==ACTION_AQUARIUM_ACCEPT,
                                         s_aqua_draw_view.approval_generation)==ESP_OK) {
        s_aqua_decision_sent=true;
        lv_label_set_text(s_aqua_prompt,"正在处理");
    }
#endif
    return true;
}

static void aqua_water_touch(lv_event_t *event)
{
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    (void)starter_script_touch(event);
#else
    aquarium_view_t view;
    if (s_aqua_entry.departing||s_aqua_draw_view.phase==AQUARIUM_PENDING||!starter_runtime_aquarium_snapshot(&view) ||
        (view.phase!=AQUARIUM_HOME && view.phase!=AQUARIUM_ACTIVE)) return;
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    if (starter_script_touch(event)) return;
#endif
    lv_indev_t *pointer=lv_indev_get_act();
    if (!pointer) return;
    lv_point_t point;lv_indev_get_point(pointer,&point);
    lv_area_t water;lv_obj_get_coords(lv_event_get_target(event),&water);
    if (point.x<water.x1 || point.x>water.x2 || point.y<water.y1 || point.y>water.y2 ||
        water.x1==water.x2 || water.y1==water.y2) return;
    uint16_t x=(uint32_t)(point.x-water.x1)*65535U/(uint32_t)(water.x2-water.x1);
    uint16_t y=(uint32_t)(point.y-water.y1)*65535U/(uint32_t)(water.y2-water.y1);
    (void)starter_runtime_aquarium_feed_at(x,y);
#endif
}

static void aqua_mic_icon(lv_event_t *event)
{
    lv_area_t area;lv_obj_get_coords(lv_event_get_target(event),&area);
    lv_draw_ctx_t *draw=lv_event_get_draw_ctx(event);
    int x=(area.x1+area.x2)/2,y=(area.y1+area.y2)/2;
    bool on=s_aqua_draw_view.mic_enabled;
    uint32_t color=on?0x72e5b4:0xc0d4e1;
    lv_draw_rect_dsc_t body;lv_draw_rect_dsc_init(&body);body.bg_opa=LV_OPA_COVER;
    aqua_oval(draw,&body,x,y-4,4,7,color);
    lv_draw_line_dsc_t line;lv_draw_line_dsc_init(&line);line.width=2;line.color=lv_color_hex(color);
    lv_point_t base[]={{x,y+3},{x,y+10},{x-5,y+10},{x+5,y+10}};
    lv_draw_line(draw,&line,&base[0],&base[1]);
    lv_draw_line(draw,&line,&base[2],&base[3]);
    if (!on) {
        lv_point_t slash[]={{x-9,y-9},{x+9,y+9}};
        line.color=lv_color_hex(0xff947e);
        lv_draw_line(draw,&line,&slash[0],&slash[1]);
    }
}

static const aquarium_view_t *aqua_controls_view(void)
{
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    return &s_aqua_draw_view;
#else
    return s_aqua_entry.departing?&s_aqua_latest_view:&s_aqua_draw_view;
#endif
}

static void aqua_menu_visibility(void)
{
    bool pending = aqua_has_approval(&s_aqua_draw_view);
    bool expanded = !pending && s_aqua_menu_deadline != 0;
    set_object_visible(s_aqua_menu, expanded);
    set_object_visible(s_aqua_menu_handle, !pending && !expanded);
    set_object_visible(s_aqua_open_mic, !pending && !expanded &&
        aqua_controls_view()->phase == AQUARIUM_ACTIVE && s_aqua_draw_view.mic_enabled);
}

static bool aqua_menu_expired(int64_t deadline, bool held, int64_t now)
{
    return deadline && !held && now >= deadline;
}

static void aqua_menu_touch(lv_event_t *event)
{
    if (!s_aqua_menu_deadline) return;
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        s_aqua_menu_held = true;
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_aqua_menu_held = false;
        s_aqua_menu_deadline = monotonic_ms() + AQUA_MENU_IDLE_MS;
    }
}

static bool aqua_released_inside(lv_event_t *event)
{
    lv_indev_t *pointer = lv_indev_get_act();
    if (!pointer || lv_indev_get_type(pointer) != LV_INDEV_TYPE_POINTER) return true;
    lv_point_t release;
    lv_indev_get_point(pointer, &release);
    return lv_obj_hit_test(lv_event_get_current_target(event), &release);
}

static void aqua_ai_click(lv_event_t *event)
{
    if (s_page != PAGE_AQUARIUM || !s_aqua_menu_deadline ||
        s_aqua_standard_incoming || s_aqua_standard_waiting || !aqua_released_inside(event)) return;
    const starter_runtime_status_t runtime = starter_runtime_status_snapshot();
    esp_err_t result = aqua_owns_ai(&runtime)
        ? starter_runtime_aquarium_ai_stop(runtime.session_generation)
        : starter_runtime_aquarium_ai_start();
    s_aqua_ai_queue_error = result != ESP_OK;
}

static void aqua_menu_open(lv_event_t *event)
{
    aquarium_view_t view;
    if (!aqua_released_inside(event) ||
        (starter_runtime_aquarium_snapshot(&view) && aqua_has_approval(&view))) return;
    s_aqua_menu_deadline = monotonic_ms() + AQUA_MENU_IDLE_MS;
    aqua_menu_visibility();
}

static void aqua_header_click(lv_event_t *event)
{
    product_action_t action=(product_action_t)(uintptr_t)lv_event_get_user_data(event);
    aquarium_phase_t expected=action==ACTION_CONTACTS?AQUARIUM_HOME:AQUARIUM_ACTIVE;
    aquarium_view_t view;
    if (!aqua_released_inside(event) || s_aqua_standard_incoming) return;
    if (s_aqua_standard_waiting) {
        if (action == ACTION_AQUARIUM_CLOSE) (void)starter_runtime_call_hangup();
        return;
    }
    if (!s_aqua_menu_deadline) return;
    const starter_runtime_status_t runtime = starter_runtime_status_snapshot();
    if (aqua_owns_ai(&runtime)) {
        if (action == ACTION_AQUARIUM_CLOSE)
            s_aqua_ai_queue_error = starter_runtime_aquarium_ai_stop(runtime.session_generation) != ESP_OK;
        return;
    }
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    if (action==ACTION_AQUARIUM_CLOSE && s_aqua_script_attach_tried &&
        !starter_script_waiting() && !lv_obj_has_flag(s_aqua_script_message,LV_OBJ_FLAG_HIDDEN)) {
        if (starter_runtime_aquarium_action(STARTER_AQUARIUM_CLOSE,0)==ESP_OK) {
            s_page=PAGE_MENU;
            render_page();
        }
        return;
    }
#endif
    bool open = starter_runtime_aquarium_snapshot(&view);
    if (open && aqua_has_approval(&view)) return;
    if (action == ACTION_AQUARIUM_CLOSE && (!open || view.phase == AQUARIUM_PENDING)) {
        /* There is no actionable aquarium view to return or hang up. */
        s_page = PAGE_MENU;
        render_page();
        return;
    }
    if (!open || (action != ACTION_AQUARIUM_CLOSE &&
         (view.phase != expected || aqua_controls_view()->phase != expected))) return;
#ifdef CONFIG_STARTER_LUA_APP
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (action == ACTION_AQUARIUM_CLOSE && view.outgoing_generation &&
        starter_script_consent(LUA_APP_CANCEL,view.outgoing_generation)) return;
#endif
    if (action == ACTION_AQUARIUM_CLOSE && view.visit_generation &&
        starter_script_consent(LUA_APP_LEAVE, view.visit_generation)) return;
    if (action == ACTION_AQUARIUM_MIC && view.visit_generation == aqua_controls_view()->visit_generation &&
        starter_script_consent(view.mic_enabled ? LUA_APP_MUTE : LUA_APP_UNMUTE, view.visit_generation)) return;
#endif
    if (action == ACTION_AQUARIUM_MIC) {
        if (view.visit_generation == aqua_controls_view()->visit_generation)
            (void)starter_runtime_aquarium_microphone(view.visit_generation, false);
    } else {
        on_action(event);
    }
}

static void aqua_collapsed_mic_click(lv_event_t *event)
{
    aquarium_view_t view;
    if (s_aqua_menu_deadline || !aqua_released_inside(event) ||
        !starter_runtime_aquarium_snapshot(&view) || view.phase != AQUARIUM_ACTIVE ||
        view.visit_generation != aqua_controls_view()->visit_generation || !view.mic_enabled) return;
    (void)starter_runtime_aquarium_microphone(view.visit_generation, true);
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

static lv_obj_t *aqua_header_button(lv_obj_t *screen,product_action_t action)
{
    bool contacts=action==ACTION_CONTACTS;
    lv_obj_t *hit=lv_obj_create(screen);
    lv_obj_remove_style_all(hit);
    /* Hit boxes stop before the water. The two right-hand controls are
     * mutually exclusive and the visible button is smaller than its hit box. */
    lv_obj_set_pos(hit,contacts?222:260,0);
    lv_obj_set_size(hit,contacts?96:58,AQUA_MENU_HEIGHT);
    lv_obj_clear_flag(hit,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(hit,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK|LV_OBJ_FLAG_ADV_HITTEST);
    /* Fill the right edge and extend inward without entering the visit title. */
    lv_obj_set_ext_click_area(hit,contacts?24:10);
    lv_obj_add_event_cb(hit,aqua_header_hit_test,LV_EVENT_HIT_TEST,NULL);
    lv_obj_add_event_cb(hit,aqua_menu_touch,LV_EVENT_ALL,NULL);
    lv_obj_add_event_cb(hit,aqua_header_click,LV_EVENT_CLICKED,(void *)(uintptr_t)action);
    lv_obj_t *visual=make_button(hit,contacts?"通讯录":"",contacts?20:13,5,
                                 contacts?68:32,28,action);
    lv_obj_set_style_shadow_width(visual,0,0);
    lv_obj_clear_flag(visual,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_event_cb(visual,on_action);
    if (!contacts) lv_obj_add_event_cb(visual,aqua_mic_icon,LV_EVENT_DRAW_MAIN_END,NULL);
    return hit;
}

static void aqua_visit_title(const char *peer)
{
    char title[sizeof(s_aqua_draw_view.peer_caption) + sizeof("...的鱼缸")];
    size_t length = strlen(peer);
    size_t cut = length;
    const lv_font_t *font = lv_obj_get_style_text_font(s_header_title, LV_PART_MAIN);
    lv_coord_t spacing = lv_obj_get_style_text_letter_space(s_header_title, LV_PART_MAIN);
    while (true) {
        snprintf(title, sizeof(title), "%.*s%s的鱼缸", (int)cut, peer, cut < length ? "..." : "");
        if (!cut || lv_txt_get_width(title, strlen(title), font, spacing, LV_TEXT_FLAG_NONE) <= AQUA_TITLE_WIDTH)
            break;
        do { --cut; } while (cut && ((unsigned char)peer[cut] & 0xc0U) == 0x80U);
    }
    lv_label_set_text(s_header_title, title);
}

static void aqua_refresh_controls(void)
{
    static const char *phases[]={"","呼叫中","","同步中",""};
    unsigned phase=(unsigned)s_aqua_draw_view.phase;
#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    if (s_aqua_entry.departing) phase=AQUARIUM_CONNECTING;
#endif
    bool active=aqua_controls_view()->phase==AQUARIUM_ACTIVE;
    if (phase==AQUARIUM_ACTIVE && s_aqua_draw_view.remote_motion && s_aqua_draw_view.peer_caption[0]) {
        aqua_visit_title(s_aqua_draw_view.peer_caption);
    } else lv_label_set_text(s_header_title,phases[phase<5?phase:0]);
    set_object_visible(s_aqua_mic,active);
    bool home=phase==AQUARIUM_HOME;
    bool pending=aqua_has_approval(&s_aqua_draw_view);
    set_object_visible(s_aqua_contacts,home);
    set_object_visible(s_aqua_popup,pending);
    aqua_menu_visibility();
    if (!pending&&s_aqua_decision_sent) {
        s_aqua_decision_sent=false;
        lv_label_set_text(s_aqua_prompt,"申请到访");
    }
    lv_obj_invalidate(s_aqua_mic);
}

#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
static bool aqua_waiting(const aquarium_view_t *view)
{
    return view->phase == AQUARIUM_REQUESTING || view->phase == AQUARIUM_PENDING ||
           view->phase == AQUARIUM_CONNECTING;
}

static void aqua_follow_position(aquarium_point_t *position, aquarium_point_t target,
                                 const lv_area_t *water, unsigned dt)
{
    /* Match both axes in screen pixels and cap the correction at 90 px/s. */
    unsigned width=water->x2-water->x1+1, height=water->y2-water->y1+1;
    int dx=(int)target.x-position->x,dy=(int)target.y-position->y;
    unsigned distance=((unsigned)aqua_abs(dx)*width+(unsigned)aqua_abs(dy)*height)/256U;
    unsigned limit=dt*23U;
    if (distance<=limit) {
        *position=target;
    } else {
        position->x=(uint16_t)(position->x+dx*(int)limit/(int)distance);
        position->y=(uint16_t)(position->y+dy*(int)limit/(int)distance);
    }
}

/* AQV1 remains authoritative. Keep presenting the local tank only while
 * the visiting fish is leaving it, then adopt the latest host view. */
static const aquarium_view_t *aqua_presentation_view(const aquarium_view_t *latest,
                                                     const lv_area_t *water,int x,int y,
                                                     bool initialize,unsigned dt)
{
    int width=water->x2-water->x1+1,height=water->y2-water->y1+1;
    bool guest_ready=latest->remote_motion&&latest->visit_generation&&latest->fish_count==2;
    bool still_here=!s_aqua_draw_view.remote_motion;
    if (initialize||!still_here) return latest;
    if (s_aqua_entry.departing) {
        if (guest_ready&&latest->visit_generation==s_aqua_entry.generation) {
            if (!aqua_departure_step(&s_aqua_entry,width,height,dt)) return &s_aqua_draw_view;
            s_aqua_entry.departing=false;
            return latest;
        }
        /* Cancellation keeps the current point, even if the fish was already
         * outside the water, and steers back into the same tank. */
        int direction=s_aqua_entry.direction;
        s_aqua_entry=aqua_entry_at(s_aqua_entry.x,s_aqua_entry.y,-direction,0,0);
    }
    if (guest_ready&&s_aqua_draw_view.fish_count==1) {
        aqua_pose_t *pose=&s_aqua_pose[0];
        s_aqua_entry=aqua_entry_at(x-water->x1*16,y-water->y1*16,pose->facing,0,
                                   latest->visit_generation);
        s_aqua_entry.playing=false;
        s_aqua_entry.departing=true;
        s_aqua_entry.vx=pose->vx;
        s_aqua_entry.vy=pose->vy;
        (void)aqua_departure_step(&s_aqua_entry,width,height,dt);
        return &s_aqua_draw_view;
    }
    /* A visit shutting down can briefly keep its last remote scene without a
     * generation. It must not introduce that room after cancelling departure. */
    return latest->remote_motion&&!latest->visit_generation?&s_aqua_draw_view:latest;
}

#endif

static void aqua_wait_pointer_release(void)
{
    for (lv_indev_t *input=lv_indev_get_next(NULL);input;input=lv_indev_get_next(input))
        if (lv_indev_get_type(input)==LV_INDEV_TYPE_POINTER && input->proc.state==LV_INDEV_STATE_PRESSED)
            lv_indev_wait_release(input);
    s_aqua_menu_held=false;
}

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static void aqua_dispatch_script_visit(const aquarium_view_t *view)
{
    if (!s_script_visit.token) return;
    if (monotonic_ms()>s_script_visit.deadline || view->phase!=AQUARIUM_HOME) {
        s_script_visit.token=0;
        return;
    }
    if (starter_script_waiting() || starter_script_consent(LUA_APP_INVITE,s_script_visit.token)) return;
    s_script_visit.token=0;
#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    /* Preserve the confirmed contact on variants with a native aquarium. */
    (void)starter_runtime_aquarium_visit_target(&s_script_visit.target);
#endif
}

static void aqua_try_script_attach(void)
{
    if (s_aqua_script_attach_tried) return;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    /* Keep one page entry pending while boot owns the same resources,
     * without changing the actual attach deadline. */
    const bool busy=atomic_load(&s_aqua_script_bootstrap_busy) || starter_voice_bootstrap_pending();
    const int64_t now=esp_timer_get_time();
    if (busy && !s_aqua_script_deferred_us) {
        s_aqua_script_deferred_us=now;
        ESP_LOGI(TAG,"script-aquarium-bootstrap waiting");
    }
    if (s_aqua_script_deferred_us) {
        const int64_t waited=now-s_aqua_script_deferred_us;
        if (waited>=AQUA_SCRIPT_BOOTSTRAP_MAX_WAIT_US) {
            s_aqua_script_attach_tried=true;
            ESP_LOGI(TAG,"script-aquarium-bootstrap expired wait-us=%" PRId64,waited);
            return;
        }
        if (busy) return;
        ESP_LOGI(TAG,"script-aquarium-bootstrap attach wait-us=%" PRId64,waited);
    }
#endif
    s_aqua_script_attach_tried=true;
    (void)starter_script_attach(SCRIPT_COMPANION,s_aqua_canvas,&s_aqua_script_channel);
}
#endif

#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
typedef enum {AQUA_SCRIPT_STARTING, AQUA_SCRIPT_VISIBLE, AQUA_SCRIPT_FAILED} aqua_script_page_t;
static aqua_script_page_t aqua_script_page_state(bool attempted,bool active,bool waiting)
{
    if (!attempted || waiting) return AQUA_SCRIPT_STARTING;
    return active ? AQUA_SCRIPT_VISIBLE : AQUA_SCRIPT_FAILED;
}

static void aqua_lua_ui_refresh(void)
{
    if (!s_aqua_canvas || s_page!=PAGE_AQUARIUM) return;
    starter_script_suspend(!s_display_awake);
    if (!starter_runtime_aquarium_snapshot(&s_aqua_latest_view)) return;
    aqua_try_script_attach();
    aqua_dispatch_script_visit(&s_aqua_latest_view);
    const bool active=starter_script_step();
    const aqua_script_page_t state=aqua_script_page_state(s_aqua_script_attach_tried,active,
                                                          starter_script_waiting());
    if (state==AQUA_SCRIPT_FAILED && !s_aqua_script_failed) {
        const starter_runtime_status_t runtime = starter_runtime_status_snapshot();
        ESP_LOGW(TAG,"aquarium screen load failed state=%u session=%" PRIu32 " phase=%u incoming=%u",
                 (unsigned)runtime.state,runtime.session_generation,
                 (unsigned)s_aqua_latest_view.phase,s_aqua_standard_incoming);
    }
    s_aqua_script_failed=state==AQUA_SCRIPT_FAILED;
    const bool phase_changed=s_aqua_draw_view.phase!=s_aqua_latest_view.phase ||
        s_aqua_draw_view.approval_generation!=s_aqua_latest_view.approval_generation ||
        s_aqua_draw_view.visit_generation!=s_aqua_latest_view.visit_generation;
    const bool controls_changed=phase_changed || !s_aqua_script_controls_ready ||
        s_aqua_draw_view.mic_enabled!=s_aqua_latest_view.mic_enabled ||
        strcmp(s_aqua_draw_view.peer_caption,s_aqua_latest_view.peer_caption);
    if (phase_changed) aqua_wait_pointer_release();
    s_aqua_draw_view=s_aqua_latest_view;
    if (controls_changed) {
        s_aqua_script_controls_ready=true;
        aqua_refresh_controls();
    }
    if (state==AQUA_SCRIPT_FAILED) {
        /* Leave the ordinary back control accessible, including on failure
         * during a visit. Keep the last package and save generation intact. */
        if (!s_aqua_menu_deadline) s_aqua_menu_deadline=monotonic_ms()+AQUA_MENU_IDLE_MS;
        set_object_visible(s_aqua_popup,false);
        set_object_visible(s_aqua_contacts,false);
        set_object_visible(s_aqua_mic,false);
        set_object_visible(s_aqua_open_mic,false);
        set_object_visible(s_aqua_menu,true);
        set_object_visible(s_aqua_menu_handle,false);
    } else if (aqua_menu_expired(s_aqua_menu_deadline,s_aqua_menu_held,monotonic_ms())) {
        s_aqua_menu_deadline=0;
        aqua_menu_visibility();
    }
    const char *message=state==AQUA_SCRIPT_FAILED ? "鱼缸加载失败，请返回后重试" : "正在加载鱼缸";
    if (state!=AQUA_SCRIPT_VISIBLE && strcmp(lv_label_get_text(s_aqua_script_message),message))
        lv_label_set_text(s_aqua_script_message,message);
    set_object_visible(s_aqua_script_message,state!=AQUA_SCRIPT_VISIBLE);
}
#define aqua_ui_refresh aqua_lua_ui_refresh
#else
static void aqua_ui_refresh(void)
{
    static aquarium_cruise_t cruise;
    static aquarium_point_t own_position;
    static bool following;
    if (!s_aqua_canvas || s_page!=PAGE_AQUARIUM) return;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    starter_script_suspend(!s_display_awake);
#endif
    if (!starter_runtime_aquarium_snapshot(&s_aqua_latest_view)) {
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        if (monotonic_ms()>s_script_visit.deadline) s_script_visit.token=0;
#endif
        if (aqua_has_approval(&s_aqua_draw_view)) {
            aqua_wait_pointer_release();
            s_aqua_draw_view.approval_generation = 0;
            aqua_refresh_controls();
        }
        return;
    }
    lv_area_t water;
    lv_obj_get_coords(s_aqua_canvas,&water);
    int previous[2][2];
    for (unsigned i=0;i<2;i++)
        aqua_display_position(&s_aqua_draw_view,&water,i,&previous[i][0],&previous[i][1]);
    int64_t now=monotonic_ms();
    uint64_t old_grass_ms=s_aqua_grass_ms;
    bool initialize=!s_aqua_interpolation_ready || !s_aqua_draw_view.fish_count;
    unsigned dt=(unsigned)LV_CLAMP(0,now-(int64_t)old_grass_ms,80);
    const aquarium_view_t *view=&s_aqua_latest_view;
    bool was_departing=!initialize&&s_aqua_entry.departing;
    uint32_t old_entry_generation=s_aqua_entry.generation;
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    aqua_try_script_attach();
    aqua_dispatch_script_visit(view);
#endif
    bool script_active=starter_script_step();
    if (!script_active)
#endif
        view=aqua_presentation_view(view,&water,previous[0][0],previous[0][1],initialize,dt);
    const aquarium_scene_t *old_scene=&s_aqua_draw_view.scene,*new_scene=&view->scene;
    bool scene_changed=old_scene->background!=new_scene->background||old_scene->count!=new_scene->count||
        memcmp(old_scene->elements,new_scene->elements,new_scene->count*sizeof(new_scene->elements[0]));
    unsigned old_fish_count=s_aqua_draw_view.fish_count;
    bool count_changed=old_fish_count!=view->fish_count;
    unsigned previous_radius[2]={0,0};
    for (unsigned i=0;i<old_fish_count;i++) previous_radius[i]=aqua_fish_radius(&s_aqua_draw_view,i);
    bool old_feed_visible=s_aqua_draw_view.feed_visible;
    aquarium_point_t old_feed=s_aqua_draw_view.feed_point;
    aquarium_pellet_t previous_pellets[AQUARIUM_FOOD_GROUPS*AQUARIUM_FOOD_PARTICLES];
    memcpy(previous_pellets,s_aqua_draw_view.pellets,sizeof(previous_pellets));
    bool name_changed=strcmp(s_aqua_draw_view.peer_caption,view->peer_caption)!=0;
    bool approval_changed=s_aqua_draw_view.approval_generation!=view->approval_generation;
    bool overlay_changed=(s_aqua_draw_view.approval_generation!=0)!=
                         (view->approval_generation!=0);
    bool phase_changed=s_aqua_draw_view.phase!=view->phase;
    bool crossing_changed=was_departing!=s_aqua_entry.departing;
    if (approval_changed || phase_changed || crossing_changed ||
        (was_departing&&old_entry_generation!=s_aqua_entry.generation) ||
        s_aqua_draw_view.visit_generation != view->visit_generation) {
        aqua_wait_pointer_release();
    }
    if (approval_changed || (phase_changed &&
        (s_aqua_draw_view.phase==AQUARIUM_PENDING||view->phase==AQUARIUM_PENDING))) {
        s_aqua_menu_deadline=0;
        lv_obj_clear_state(s_aqua_reject_button,LV_STATE_PRESSED);
        lv_obj_clear_state(s_aqua_accept_button,LV_STATE_PRESSED);
        if (s_aqua_decision_sent) {
            s_aqua_decision_sent=false;
            lv_label_set_text(s_aqua_prompt,"申请到访");
        }
    }
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    if (script_active) {
        bool controls_changed = !s_aqua_script_controls_ready || phase_changed || approval_changed ||
            s_aqua_draw_view.mic_enabled != view->mic_enabled || name_changed;
        s_aqua_draw_view = *view;
        s_aqua_entry=(aqua_entry_t){0};
        s_aqua_interpolation_ready=false;
        s_aqua_script_controls_ready = true;
        if (controls_changed) {
            aqua_refresh_controls();
            lv_obj_invalidate(lv_scr_act());
        }
        if (aqua_menu_expired(s_aqua_menu_deadline, s_aqua_menu_held, monotonic_ms())) {
            s_aqua_menu_deadline = 0;
            aqua_menu_visibility();
        }
        return;
    }
#endif
    bool mouth_step=old_grass_ms/110U!=(uint64_t)now/110U;
    bool appearance_changed[2]={false,false};
    for (unsigned i=0;i<old_fish_count&&i<view->fish_count;i++) {
        const aquarium_fish_t *old=&s_aqua_draw_view.fish[i],*next=&view->fish[i];
        uint8_t previous_voice=s_aqua_draw_view.speaking[i]&0xe0U,voice=view->speaking[i]&0xe0U;
        appearance_changed[i]=name_changed||s_aqua_draw_view.eaten[i]!=view->eaten[i]||
            previous_voice!=voice||(voice&&mouth_step)||
            old->color!=next->color||memcmp(old->outline,next->outline,sizeof(old->outline));
    }
    uint32_t duration=view->remote_motion?220U:75U;
    uint32_t generation=view->visit_generation;
    bool new_visit=!initialize&&generation&&generation!=s_aqua_draw_view.visit_generation;
    bool authority_changed=view->remote_motion!=s_aqua_draw_view.remote_motion;
    unsigned old_own=s_aqua_draw_view.remote_motion?1U:0U;
    unsigned own=view->remote_motion?1U:0U;
    bool was_waiting=!initialize&&aqua_waiting(&s_aqua_draw_view);
    bool waiting=aqua_waiting(view);
    if (initialize) {
        s_aqua_entry=(aqua_entry_t){.generation=generation};
        s_aqua_pose[0]=s_aqua_pose[1]=(aqua_pose_t){.facing=1};
        own_position=(aquarium_point_t){view->positions[2*own],view->positions[2*own+1]};
        following=false;
    } else if (authority_changed) {
        s_aqua_pose[own]=s_aqua_pose[old_own];
        previous[own][0]=previous[old_own][0];
        previous[own][1]=previous[old_own][1];
        if (!view->remote_motion && s_aqua_entry.playing) {
            int x=previous[own][0]-water.x1*16,y=previous[own][1]-water.y1*16;
            int target=aqua_px(view->positions[0],water.x2-water.x1+1)*16;
            s_aqua_entry=aqua_entry_at(x,y,target>=x?1:-1,own,0);
        }
    }
    if (new_visit&&(!view->remote_motion||was_departing)) {
        int width=water.x2-water.x1+1,height=water.y2-water.y1+1;
        int direction=view->remote_motion?s_aqua_entry.direction:1;
        int origin=view->remote_motion?
            (direction>0?-AQUA_EXIT_MARGIN:width+AQUA_EXIT_MARGIN)*16:-36*16;
        int y=LV_CLAMP(26,aqua_px(view->positions[3],height)+25,height-20)*16;
        if (view->remote_motion) y=s_aqua_entry.y;
        s_aqua_entry=aqua_entry_at(origin,y,direction,1,generation);
        if (view->remote_motion) {
            s_aqua_pose[0]=(aqua_pose_t){.facing=1};
            aqua_display_position(view,&water,0,&previous[0][0],&previous[0][1]);
        } else s_aqua_pose[1]=(aqua_pose_t){.facing=1};
        aqua_display_position(view,&water,1,&previous[1][0],&previous[1][1]);
    } else if (!generation&&!s_aqua_entry.departing&&s_aqua_entry.generation&&view->fish_count<2) {
        s_aqua_entry=(aqua_entry_t){0};
    }
    bool mic_enabled=s_aqua_entry.departing?s_aqua_latest_view.mic_enabled:view->mic_enabled;
    bool mic_changed=mic_enabled!=s_aqua_draw_view.mic_enabled;
    if (initialize || authority_changed || new_visit || count_changed) {
        memcpy(s_aqua_from,view->positions,sizeof(s_aqua_from));
        memcpy(s_aqua_to,view->positions,sizeof(s_aqua_to));
        s_aqua_motion_ms=now;
        s_aqua_interpolation_ready=true;
    } else if (memcmp(s_aqua_to,view->positions,sizeof(s_aqua_to))) {
        uint32_t elapsed=(uint32_t)(now-s_aqua_motion_ms);
        for (unsigned i=0;i<4;i++)
            s_aqua_from[i]=(uint16_t)aqua_lerp(s_aqua_from[i],s_aqua_to[i],elapsed,duration);
        memcpy(s_aqua_to,view->positions,sizeof(s_aqua_to));
        s_aqua_motion_ms=now;
    }
    s_aqua_draw_view=*view;
    s_aqua_draw_view.mic_enabled=mic_enabled;
    for (unsigned i=0;i<4;i++) s_aqua_draw_view.positions[i]=(uint16_t)
        aqua_lerp(s_aqua_from[i],s_aqua_to[i],(uint32_t)(now-s_aqua_motion_ms),duration);
    aquarium_point_t target={s_aqua_draw_view.positions[2*own],s_aqua_draw_view.positions[2*own+1]};
    if (waiting) {
        if (!was_waiting) cruise=view->cruise;
        target=aquarium_cruise_preview(&cruise,(uint32_t)now);
    }
    following=following||waiting||was_waiting||(!initialize&&authority_changed);
    if (following) {
        aqua_follow_position(&own_position,target,&water,dt);
        following=waiting||own_position.x!=target.x||own_position.y!=target.y;
    } else own_position=target;
    s_aqua_draw_view.positions[2*own]=own_position.x;
    s_aqua_draw_view.positions[2*own+1]=own_position.y;
    if (s_aqua_entry.playing&&!new_visit) {
        unsigned other=s_aqua_entry.slot;
        int width=water.x2-water.x1+1,height=water.y2-water.y1+1;
        int target_x=aqua_px(s_aqua_draw_view.positions[2*other],width)*16;
        int target_y=aqua_px(s_aqua_draw_view.positions[2*other+1],height)*16;
        aqua_entry_step(&s_aqua_entry,target_x,target_y,18*16,(height-16)*16,dt);
    }
    bool redraw=initialize||authority_changed||new_visit||count_changed||scene_changed;
    for (unsigned i=0;i<s_aqua_draw_view.fish_count;i++) {
        int x,y;
        aqua_display_position(&s_aqua_draw_view,&water,i,&x,&y);
        aqua_pose_t *pose=&s_aqua_pose[i];
        aqua_pose_t old=*pose;
        if (!initialize) aqua_pose_step(pose,x-previous[i][0],y-previous[i][1],dt,
                                   aquarium_fish_style(&s_aqua_draw_view.fish[i]));
        if (redraw) continue;
        int old_x=previous[i][0]/16,old_y=previous[i][1]/16;
        int new_x=x/16,new_y=y/16;
        bool pose_changed=old.yaw!=pose->yaw || old.pitch/16!=pose->pitch/16 ||
            (LV_MAX(old.effort,pose->effort)>=128 &&
             (old.phase/2048U!=pose->phase/2048U||old.effort/32!=pose->effort/32));
        if (i>=old_fish_count||old_x!=new_x||old_y!=new_y||pose_changed||appearance_changed[i]) {
            lv_area_t next=aqua_fish_extent(&water,new_x,new_y,aqua_fish_radius(&s_aqua_draw_view,i));
            if (i<old_fish_count) {
                lv_area_t before=aqua_fish_extent(&water,old_x,old_y,previous_radius[i]);
                lv_obj_invalidate_area(s_aqua_canvas,&before);
            }
            lv_obj_invalidate_area(s_aqua_canvas,&next);
        }
    }
    if (s_aqua_entry.elapsed==AQUA_ENTRY_MS) s_aqua_entry.playing=false;
    s_aqua_grass_ms=(uint64_t)now;
    bool menu_expired=aqua_menu_expired(s_aqua_menu_deadline,s_aqua_menu_held,now);
    if (menu_expired) s_aqua_menu_deadline=0;
    if (initialize || phase_changed || mic_changed || name_changed || approval_changed ||
        crossing_changed) aqua_refresh_controls();
    else if (menu_expired) aqua_menu_visibility();
    /* Changing the full-screen overlay also changes its composition over the
     * header and margins. Repaint that layer once, then resume local damage. */
    if (overlay_changed) {
        lv_obj_invalidate(lv_scr_act());
        return;
    }
    if (redraw) {
        lv_obj_invalidate(s_aqua_canvas);
        return;
    }
    if (old_grass_ms/AQUA_CAUSTIC_MS!=s_aqua_grass_ms/AQUA_CAUSTIC_MS) {
        uint32_t seed=s_aqua_draw_view.scene.fish.seed;
        for(unsigned i=0;i<aqua_caustic_count(&s_aqua_draw_view);i++){
            lv_area_t old=aqua_caustic_box(&water,seed,(uint32_t)(old_grass_ms/AQUA_CAUSTIC_MS),i);
            lv_area_t next=aqua_caustic_box(&water,seed,(uint32_t)(s_aqua_grass_ms/AQUA_CAUSTIC_MS),i);
            lv_obj_invalidate_area(s_aqua_canvas,&old);
            lv_obj_invalidate_area(s_aqua_canvas,&next);
        }
    }
    lv_point_t from=aqua_feed_position(&water,old_feed);
    lv_point_t to=aqua_feed_position(&water,s_aqua_draw_view.feed_point);
    bool feed_visible=s_aqua_draw_view.feed_visible;
    if (old_feed_visible!=feed_visible||(feed_visible&&(from.x!=to.x||from.y!=to.y))) {
        if (old_feed_visible) aqua_invalidate_feed(from);
        if (feed_visible) aqua_invalidate_feed(to);
    }
    for (unsigned i=0;i<AQUARIUM_FOOD_GROUPS*AQUARIUM_FOOD_PARTICLES;i++) {
        const aquarium_pellet_t *old=&previous_pellets[i],*next=&s_aqua_draw_view.pellets[i];
        lv_point_t before=aqua_feed_position(&water,old->point),after=aqua_feed_position(&water,next->point);
        uint8_t old_opacity=aqua_pellet_opacity(old->opacity),opacity=aqua_pellet_opacity(next->opacity);
        if (old_opacity==opacity&&(!opacity||(before.x==after.x&&before.y==after.y))) continue;
        if (old_opacity) {
            lv_area_t box={before.x-2,before.y-2,before.x+2,before.y+2};
            lv_obj_invalidate_area(s_aqua_canvas,&box);
        }
        if (opacity) {
            lv_area_t box={after.x-2,after.y-2,after.x+2,after.y+2};
            lv_obj_invalidate_area(s_aqua_canvas,&box);
        }
    }
    for(unsigned i=0;i<2;i++){
        aqua_bubble_t before=aqua_bottom_bubble(&water,new_scene->background,old_grass_ms,i);
        aqua_bubble_t after=aqua_bottom_bubble(&water,new_scene->background,s_aqua_grass_ms,i);
        if(before.opacity==after.opacity&&(!after.opacity||
            (before.centre.x==after.centre.x&&before.centre.y==after.centre.y)))continue;
        if(before.opacity)aqua_invalidate_bubble(before.centre,3);
        if(after.opacity)aqua_invalidate_bubble(after.centre,3);
    }
    const aquarium_scene_t *plants=new_scene;
    for (unsigned i=0;i<plants->count;i++) {
        const aquarium_element_t *e=&plants->elements[i];
        if ((e->kind!=3&&e->kind!=4)||aqua_plant_time(old_grass_ms,e->id)==aqua_plant_time(s_aqua_grass_ms,e->id))
            continue;
        lv_area_t box=aqua_element_box(&water,e),extent=aqua_plant_extent(&box);
        lv_obj_invalidate_area(s_aqua_canvas,&extent);
    }
}

#endif

static void aqua_present_standard_call(void)
{
    if (s_aqua_standard_incoming) {
        set_object_visible(s_aqua_popup, true);
        set_object_visible(s_aqua_menu, false);
        set_object_visible(s_aqua_menu_handle, false);
    } else if (s_aqua_standard_waiting) {
        if (strcmp(lv_label_get_text(s_header_title), "呼叫中"))
            lv_label_set_text(s_header_title, "呼叫中");
        set_object_visible(s_aqua_contacts, false);
        set_object_visible(s_aqua_menu, true);
        set_object_visible(s_aqua_menu_handle, false);
    }
}

static void aqua_sync_standard_call(bool incoming, bool waiting)
{
    if (incoming != s_aqua_standard_incoming || waiting != s_aqua_standard_waiting) {
        aqua_wait_pointer_release();
        s_aqua_standard_incoming = incoming;
        s_aqua_standard_waiting = waiting;
        s_aqua_standard_decision_sent = false;
        aqua_refresh_controls();
        lv_label_set_text(s_aqua_prompt, "申请到访");
    }
    aqua_present_standard_call();
}

static bool aqua_standard_decision(lv_event_t *event, product_action_t action)
{
    if (!s_aqua_standard_incoming || s_page != PAGE_AQUARIUM ||
        (action != ACTION_AQUARIUM_ACCEPT && action != ACTION_AQUARIUM_REJECT))
        return false;
    if (!s_aqua_standard_decision_sent && aqua_released_inside(event) &&
        starter_runtime_product_snapshot().call_incoming) {
        const esp_err_t result = action == ACTION_AQUARIUM_ACCEPT
            ? starter_runtime_call_accept() : starter_runtime_call_reject();
        if (result == ESP_OK) {
            s_aqua_standard_decision_sent = true;
            lv_label_set_text(s_aqua_prompt, "正在处理");
        }
    }
    return true;
}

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
    strcpy(layout->text, text);
    while (text[end]) {
        end += _lv_txt_get_next_line(text + end, font, spacing, AQUA_CAPTION_WIDTH,
                                     NULL, LV_TEXT_FLAG_NONE);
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

static void aqua_ai_refresh(const starter_runtime_status_t *runtime, int64_t now)
{
    const bool owns = aqua_owns_ai(runtime);
    bool home = aqua_controls_view()->phase == AQUARIUM_HOME;
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    home = home && lv_obj_has_flag(s_aqua_script_message, LV_OBJ_FLAG_HIDDEN);
#endif
    const bool call_overlay = s_aqua_standard_incoming || s_aqua_standard_waiting ||
        aqua_has_approval(&s_aqua_draw_view);
    aqua_ai_set_visible(s_aqua_ai_button, (home || owns) && !call_overlay);
    aqua_ai_set_visible(s_aqua_contacts, home && !owns && !call_overlay);
    lv_obj_t *button_text = lv_obj_get_child(s_aqua_ai_button, 0);
    const char *action = owns ? "结束" : "AI";
    if (strcmp(lv_label_get_text(button_text), action)) lv_label_set_text(button_text, action);

    const uint32_t generation = owns ? runtime->session_generation : 0U;
    if (generation != s_aqua_caption_generation) {
        s_aqua_caption_generation = generation;
        s_aqua_caption_sequence = 0;
        aqua_caption_clear();
    }

    const char *notice = NULL;
    if (!call_overlay && (home || owns)) {
        if (s_aqua_ai_queue_error) {
            notice = "操作失败，请重试";
        } else if (owns && runtime->state == STARTER_RUNTIME_AI_CONNECTING) {
            notice = "正在连接 AI…";
        } else if (!owns) {
            switch (starter_runtime_aquarium_ai_feedback()) {
            case STARTER_AQUARIUM_AI_BUSY: notice = "设备忙，请稍后重试"; break;
            case STARTER_AQUARIUM_AI_MUTED: notice = XIAOTAI_AI_GLOBAL_MUTE_MESSAGE; break;
            case STARTER_AQUARIUM_AI_UNAVAILABLE: notice = "AI 服务暂不可用，请重试"; break;
            case STARTER_AQUARIUM_AI_FAILED: notice = "AI 连接失败，请重试"; break;
            default: break;
            }
        }
    }
    char updated_caption[STARTER_AI_SUBTITLE_SIZE];
    uint32_t segment;
    const bool updated = generation && starter_runtime_aquarium_caption(
        generation, &s_aqua_caption_sequence, &segment, updated_caption);
    if (call_overlay || notice != s_aqua_caption.notice) {
        aqua_caption_clear();
        s_aqua_caption.notice = notice;
        if (notice) {
            aqua_caption_text_t layout = {0};
            aqua_caption_layout(&layout, notice);
            while (layout.next < layout.count && layout.next < AQUA_CAPTION_LINES)
                aqua_caption_push(&layout);
        }
    }
    if (updated && !call_overlay && !notice) aqua_caption_update(segment, updated_caption, now);
    aqua_caption_tick(now);
}

static void aqua_ui_timer(lv_timer_t *timer)
{
    (void)timer;
    if (s_page != PAGE_AQUARIUM || !s_aqua_canvas) return;
    const starter_runtime_status_t runtime = starter_runtime_status_snapshot();
    const int64_t now = monotonic_ms();
    if (aqua_owns_ai(&runtime)) s_aqua_menu_deadline = now + AQUA_MENU_IDLE_MS;
    aqua_ui_refresh();
    if (s_page == PAGE_AQUARIUM) {
        aqua_ai_refresh(&runtime, now);
        aqua_present_standard_call();
    }
}

static lv_obj_t *aqua_decision_button(lv_obj_t *panel,const char *text,int x,product_action_t action)
{
    lv_obj_t *button=make_button(panel,text,x,63,112,48,action);
    /* Clear the theme's delayed press transition. A replacement approval
     * must look unpressed immediately, even if the old finger is held. */
    lv_obj_remove_style_all(button);
    lv_obj_set_pos(button,x,63);
    lv_obj_set_size(button,112,48);
    lv_obj_set_style_radius(button,12,0);
    lv_obj_set_style_bg_opa(button,LV_OPA_COVER,0);
    lv_obj_set_style_bg_color(button,lv_color_hex(0x17313d),0);
    lv_obj_set_style_bg_color(button,lv_color_hex(0x205064),LV_STATE_PRESSED);
    lv_obj_set_style_text_color(button,lv_color_hex(0xf2f7fb),0);
    lv_obj_set_ext_click_area(button,0);
    lv_obj_add_flag(button,LV_OBJ_FLAG_PRESS_LOCK);
    return button;
}

static void render_aquarium(lv_obj_t *screen)
{
#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    s_aqua_interpolation_ready=false;
#else
    s_aqua_draw_view=(aquarium_view_t){0};
#endif
    s_aqua_decision_sent=false;
    s_aqua_standard_incoming=false;
    s_aqua_standard_waiting=false;
    s_aqua_standard_decision_sent=false;
    s_aqua_menu_held=false;
    s_aqua_menu_deadline=0;
    s_aqua_ai_queue_error = false;
    s_aqua_caption_generation = 0;
    s_aqua_caption_sequence = 0;
    s_aqua_caption = (aqua_caption_state_t){0};
    s_aqua_canvas=lv_obj_create(screen);lv_obj_remove_style_all(s_aqua_canvas);
    lv_obj_set_pos(s_aqua_canvas,8,AQUA_MENU_HEIGHT);lv_obj_set_size(s_aqua_canvas,304,192);
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    lv_obj_set_style_text_font(s_aqua_canvas,product_ui_font(),0);
#endif
    lv_obj_clear_flag(s_aqua_canvas,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_aqua_canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(s_aqua_canvas,aqua_draw,LV_EVENT_DRAW_MAIN,NULL);
    lv_obj_add_event_cb(s_aqua_canvas,aqua_water_touch,LV_EVENT_CLICKED,NULL);
    lv_obj_add_event_cb(s_aqua_canvas,aqua_menu_touch,LV_EVENT_ALL,NULL);
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    lv_obj_add_event_cb(s_aqua_canvas,starter_script_pointer,LV_EVENT_ALL,NULL);
#endif
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    s_aqua_script_controls_ready = false;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    s_aqua_script_attach_tried=false;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    s_aqua_script_deferred_us=0;
#endif
#else
    if (starter_runtime_aquarium_snapshot(&s_aqua_latest_view))
        (void)starter_script_attach(SCRIPT_COMPANION, s_aqua_canvas, &s_aqua_script_channel);
#endif
#endif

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

    s_aqua_menu=lv_obj_create(screen);
    lv_obj_remove_style_all(s_aqua_menu);
    lv_obj_set_size(s_aqua_menu,320,AQUA_MENU_HEIGHT);
    lv_obj_set_style_bg_color(s_aqua_menu,lv_color_hex(0x102732),0);
    lv_obj_set_style_bg_opa(s_aqua_menu,LV_OPA_90,0);
    lv_obj_clear_flag(s_aqua_menu,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_aqua_menu,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(s_aqua_menu,aqua_menu_touch,LV_EVENT_ALL,NULL);
    lv_obj_t *back=make_header_back_button(s_aqua_menu,ACTION_AQUARIUM_CLOSE);
    lv_obj_set_pos(back,2,0);
    lv_obj_set_size(back,48,AQUA_MENU_HEIGHT);
    lv_obj_set_ext_click_area(back,0);
    lv_obj_add_flag(back,LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_remove_event_cb(back,on_action);
    lv_obj_add_event_cb(back,aqua_menu_touch,LV_EVENT_ALL,NULL);
    lv_obj_add_event_cb(back,aqua_header_click,LV_EVENT_CLICKED,(void *)(uintptr_t)ACTION_AQUARIUM_CLOSE);
    s_header_title=make_label(s_aqua_menu,"",56,8,AQUA_TITLE_WIDTH,lv_color_hex(0xe6f1f5));
    lv_label_set_long_mode(s_header_title,LV_LABEL_LONG_DOT);
    lv_obj_set_height(s_header_title,22);
    s_aqua_mic=aqua_header_button(s_aqua_menu,ACTION_AQUARIUM_MIC);
    s_aqua_contacts=aqua_header_button(s_aqua_menu,ACTION_CONTACTS);
    s_aqua_ai_button=make_button(s_aqua_menu,"AI",62,5,68,28,ACTION_AQUARIUM_CLOSE);
    lv_obj_remove_event_cb(s_aqua_ai_button,on_action);
    lv_obj_set_ext_click_area(s_aqua_ai_button,0);
    lv_obj_add_flag(s_aqua_ai_button,LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(s_aqua_ai_button,aqua_menu_touch,LV_EVENT_ALL,NULL);
    lv_obj_add_event_cb(s_aqua_ai_button,aqua_ai_click,LV_EVENT_CLICKED,NULL);

    s_aqua_menu_handle=lv_obj_create(screen);
    lv_obj_remove_style_all(s_aqua_menu_handle);
    lv_obj_set_pos(s_aqua_menu_handle,126,0);
    lv_obj_set_size(s_aqua_menu_handle,68,AQUA_MENU_HEIGHT);
    lv_obj_clear_flag(s_aqua_menu_handle,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_aqua_menu_handle,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(s_aqua_menu_handle,aqua_menu_open,LV_EVENT_CLICKED,NULL);
    lv_obj_t *grip=lv_obj_create(s_aqua_menu_handle);
    lv_obj_remove_style_all(grip);
    lv_obj_set_pos(grip,20,10);
    lv_obj_set_size(grip,28,4);
    set_bg(grip,lv_color_hex(0x88a7b3));
    lv_obj_set_style_radius(grip,LV_RADIUS_CIRCLE,0);
    lv_obj_clear_flag(grip,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);

    s_aqua_open_mic=lv_obj_create(screen);
    lv_obj_remove_style_all(s_aqua_open_mic);
    /* Match the expanded mic hit area without extending into the water. */
    lv_obj_set_pos(s_aqua_open_mic,250,0);
    lv_obj_set_size(s_aqua_open_mic,70,AQUA_MENU_HEIGHT);
    lv_obj_clear_flag(s_aqua_open_mic,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_aqua_open_mic,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(s_aqua_open_mic,aqua_collapsed_mic_click,LV_EVENT_CLICKED,NULL);
    lv_obj_t *mic_icon=lv_obj_create(s_aqua_open_mic);
    lv_obj_remove_style_all(mic_icon);
    lv_obj_set_pos(mic_icon,36,4);
    lv_obj_set_size(mic_icon,24,28);
    set_bg(mic_icon,lv_color_hex(0x102732));
    lv_obj_set_style_radius(mic_icon,8,0);
    lv_obj_clear_flag(mic_icon,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(mic_icon,aqua_mic_icon,LV_EVENT_DRAW_MAIN_END,NULL);

    aqua_menu_visibility();

    s_aqua_popup=lv_obj_create(screen);lv_obj_remove_style_all(s_aqua_popup);
    lv_obj_add_flag(s_aqua_popup,LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(s_aqua_popup,320,240);
    lv_obj_clear_flag(s_aqua_popup,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_aqua_popup,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_set_style_bg_color(s_aqua_popup,lv_color_black(),0);
    lv_obj_set_style_bg_opa(s_aqua_popup,LV_OPA_30,0);
    lv_obj_t *panel=lv_obj_create(s_aqua_popup);lv_obj_remove_style_all(panel);
    lv_obj_set_pos(panel,24,56);lv_obj_set_size(panel,272,128);
    /* Keep the modal hit shield and button locations. Leave the water
     * visible through the panel so the fish can still be seen swimming. */
    set_bg(panel,lv_color_hex(0x122c3e));
    lv_obj_set_style_bg_opa(panel,LV_OPA_30,0);
    lv_obj_set_style_radius(panel,14,0);
    lv_obj_clear_flag(panel,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(panel,LV_OBJ_FLAG_PRESS_LOCK);
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    s_aqua_script_failed=false;
    s_aqua_script_message=make_label(s_aqua_canvas,"正在加载鱼缸",16,84,272,lv_color_hex(0xe6f1f5));
    lv_obj_set_style_text_align(s_aqua_script_message,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_clear_flag(s_aqua_script_message,LV_OBJ_FLAG_CLICKABLE);
#endif
    s_aqua_prompt=make_label(panel,"申请到访",12,15,248,lv_color_hex(0xf2f7fb));
    lv_obj_set_style_text_align(s_aqua_prompt,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_set_style_bg_color(s_aqua_prompt,lv_color_hex(0x122c3e),0);
    lv_obj_set_style_bg_opa(s_aqua_prompt,LV_OPA_TRANSP,0);
    s_aqua_reject_button=aqua_decision_button(panel,"拒绝",14,ACTION_AQUARIUM_REJECT);
    s_aqua_accept_button=aqua_decision_button(panel,"同意",146,ACTION_AQUARIUM_ACCEPT);
    aqua_ui_timer(NULL);
#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    ESP_LOGI(TAG,"aquarium view shown fish=%u phase=%u mic=%u",
        s_aqua_draw_view.fish_count,(unsigned)s_aqua_draw_view.phase,s_aqua_draw_view.mic_enabled);
#endif
}

static esp_err_t product_open_aquarium_ui(void)
{
    esp_err_t result=starter_runtime_aquarium_action(STARTER_AQUARIUM_OPEN,0);
    if (result!=ESP_OK) return result;
    s_page=PAGE_AQUARIUM;render_page();
    return ESP_OK;
}

#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
static void aqua_open_async(void *unused)
{
    (void)unused;
    (void)product_open_aquarium_ui();
}
#endif

esp_err_t starter_product_show_aquarium(void)
{
    if (!starter_product_full_ui_available()) return ESP_ERR_INVALID_STATE;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    return script_ui_submit(SCRIPT_UI_AQUARIUM);
#else
    if (!lvgl_port_lock(100)) return ESP_ERR_TIMEOUT;
    lv_res_t result=lv_async_call(aqua_open_async,NULL);
    lvgl_port_unlock();
    return result==LV_RES_OK?ESP_OK:ESP_ERR_NO_MEM;
#endif
}
