/* Render-space positions use sixteenths of a pixel. Simulation and AQV1
 * continue to own the target positions, food and fish identity. */
enum { AQUA_ENTRY_MS = 2600, AQUA_ENTRY_BLEND_MS = 800, AQUA_EXIT_MARGIN = 50 };
typedef struct {
    int vx, vy, pitch, yaw, effort, turn_pixels;
    uint16_t phase;
    int facing;
} aqua_pose_t;

typedef struct {
    int x, y, vx, vy, start_x, start_y, direction;
    uint16_t elapsed;
    uint32_t generation;
    bool playing, departing;
    unsigned slot;
} aqua_entry_t;

static aqua_pose_t s_aqua_pose[2];
static aqua_entry_t s_aqua_entry;

static int aqua_abs(int value)
{
    return value<0?-value:value;
}

static int aqua_approach(int value,int goal,int limit)
{
    return value+LV_CLAMP(-limit,goal-value,limit);
}

static int aqua_smooth(unsigned fraction)
{
    /* Cubic smoothstep in Q10, with zero slope at both ends. */
    int t=(int)LV_MIN(fraction,1024U);
    return (t*t/1024)*(3072-2*t)/1024;
}

static aqua_entry_t aqua_entry_at(int x,int y,int direction,unsigned slot,uint32_t generation)
{
    return (aqua_entry_t){.x=x,.y=y,.start_x=x,.start_y=y,.direction=direction,
                          .vx=direction*420,.playing=true,.slot=slot,.generation=generation};
}

/* Return true on the frame after the whole fish and its caption have left. */
static bool aqua_departure_step(aqua_entry_t *entry,int width,int height,unsigned dt)
{
    int edge=(entry->direction>0?width+AQUA_EXIT_MARGIN:-AQUA_EXIT_MARGIN)*16;
    if (entry->x==edge) return true;
    entry->vx=aqua_approach(entry->vx,entry->direction*2240,(int)dt*7);
    entry->vy=aqua_approach(entry->vy,0,(int)dt*3);
    int x=entry->x+entry->vx*(int)dt/1000;
    entry->x=entry->direction>0?LV_MIN(edge,x):LV_MAX(edge,x);
    entry->y=LV_CLAMP(18*16,entry->y+entry->vy*(int)dt/1000,(height-16)*16);
    return false;
}

static void aqua_entry_step(aqua_entry_t *entry,int target_x,int target_y,
                            int top,int bottom,unsigned dt)
{
    entry->elapsed=(uint16_t)LV_MIN(AQUA_ENTRY_MS,entry->elapsed+dt);
    unsigned t=entry->elapsed;
    /* The rising approach has its own steering target. Gradually steer
     * into the live swimmer, which can keep changing under the animation. */
    int travel=aqua_smooth(t*1024U/1900U);
    int guide_x=entry->start_x+(target_x-entry->start_x)*travel/1024;
    int guide_y=entry->start_y+(target_y-entry->start_y)*travel/1024;
    guide_y-=22*16*aqua_blade_sin((uint16_t)(travel*32))/1024;
    guide_y=LV_CLAMP(top,guide_y,bottom);
    /* Alternate a short push with a longer glide; acceleration limits
     * apply to both axes, including when the live target changes. */
    unsigned cycle=t%680U;
    int thrust=cycle<230U?3:2;
    int target_vx=entry->direction*LV_CLAMP(-850,(guide_x-entry->x)*4*entry->direction,2550);
    int target_vy=LV_CLAMP(-1050,(guide_y-entry->y)*4,1050);
    entry->vx=aqua_approach(entry->vx,target_vx,(int)dt*thrust);
    entry->vy=aqua_approach(entry->vy,target_vy,(int)dt*thrust);
    entry->x+=entry->vx*(int)dt/1000;
    entry->y=LV_CLAMP(top,entry->y+entry->vy*(int)dt/1000,bottom);
}

static void aqua_pose_step(aqua_pose_t *pose,int dx,int dy,unsigned dt,unsigned style)
{
    if (!dt) return;
    int vx=dx*1000/(int)dt,vy=dy*1000/(int)dt;
    int previous_vx=pose->vx,previous_vy=pose->vy;
    pose->vx+=(vx-pose->vx)*(int)dt/(90+(int)dt);
    pose->vy+=(vy-pose->vy)*(int)dt/(90+(int)dt);
    int direction=pose->facing;
    if (direction*dx<0) pose->turn_pixels+=aqua_abs(dx);
    else pose->turn_pixels=LV_MAX(0,pose->turn_pixels-aqua_abs(dx));
    /* A brief network correction must not turn the fish. */
    if (pose->turn_pixels>=32&&direction*pose->vx<-35) {
        pose->facing=-direction;
        pose->turn_pixels=0;
    }
    pose->yaw=aqua_approach(pose->yaw,pose->facing<0?32768:0,(int)dt*72);
    int pitch=0;
    int speed=aqua_abs(pose->vx)+aqua_abs(pose->vy)/2;
    if (speed>18) pitch=LV_CLAMP(-380,pose->vy*450/(aqua_abs(pose->vx)+125),380);
    pose->pitch=aqua_approach(pose->pitch,pitch,(int)dt*2);
    int distance=aqua_abs(dx)+aqua_abs(dy)*3/4;
    static const uint8_t tail_rate[]={132,119,161,147};
    static const uint8_t tail_strength[]={104,113,91,102};
    pose->phase=(uint16_t)(pose->phase+distance*tail_rate[style]);
    int drive=LV_CLAMP(0,(speed-75)*2,700);
    int prior_speed=aqua_abs(previous_vx)+aqua_abs(previous_vy)/2;
    int thrust=LV_CLAMP(0,(speed-prior_speed)*5,170);
    drive=LV_MIN(800,(drive*tail_strength[style])/100+thrust);
    pose->effort=aqua_approach(pose->effort,drive,(int)dt*(drive>pose->effort?4:2));
}

static int aqua_pose_axis(const aqua_pose_t *pose)
{
    return aqua_blade_sin((uint16_t)(pose->yaw+16384));
}

static lv_point_t aqua_fish_point(const aqua_pose_t *pose,int x,int y,
                                  int dx,int dy,unsigned along)
{
    int axis=aqua_pose_axis(pose);
    int wave=aqua_blade_sin((uint16_t)((pose->phase&0xf800U)-along*108U));
    /* Head stays stable. Deflection grows quadratically down the body. */
    int effort=pose->effort>=128?pose->effort/32*32:0;
    int bend=wave*effort/1024*(int)(along*along)/65536;
    int local_y=dy*256+bend;
    int pitch=pose->pitch/16*16;
    int flat=1024-aqua_abs(pitch)/6;
    int flank=aqua_blade_sin((uint16_t)pose->yaw)*local_y/(1024*900);
    return (lv_point_t){
        x+(dx*flat-pitch*local_y/256)*axis/(1024*1024)+flank,
        y+(pitch*dx+local_y*4)/1024
    };
}

static void aqua_display_position(const aquarium_view_t *view,const lv_area_t *water,
                                  unsigned slot,int *x,int *y)
{
    int x16=(int)((uint32_t)view->positions[slot*2]*(unsigned)(water->x2-water->x1+1)*16/65535U);
    int y16=(int)((uint32_t)view->positions[slot*2+1]*(unsigned)(water->y2-water->y1+1)*16/65535U);
    if (slot==0&&s_aqua_entry.departing) {
        x16=s_aqua_entry.x;
        y16=s_aqua_entry.y;
    } else if (slot==s_aqua_entry.slot&&s_aqua_entry.playing) {
        int t=(int)s_aqua_entry.elapsed-(AQUA_ENTRY_MS-AQUA_ENTRY_BLEND_MS);
        int mix=aqua_smooth((unsigned)LV_MAX(0,t)*1024U/AQUA_ENTRY_BLEND_MS);
        x16=s_aqua_entry.x+(x16-s_aqua_entry.x)*mix/1024;
        y16=s_aqua_entry.y+(y16-s_aqua_entry.y)*mix/1024;
    }
    *x=x16+water->x1*16;
    *y=y16+water->y1*16;
}
