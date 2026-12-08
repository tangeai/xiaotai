#include "xiaotai_script_host.h"
#include <string.h>

bool script_host_parse(lua_app_package_t *package, const uint8_t *data, size_t size)
{
    if (!package || !data || size <= SCRIPT_HOST_HEADER || size > LUA_APP_PACKAGE_MAX ||
        memcmp(data,"XSA1",4) ||
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
        data[4]!=SCRIPT_HOST_LUA ||
#else
        (data[4]!=SCRIPT_HOST_LUA && data[4]!=SCRIPT_HOST_PYTHON) ||
#endif
        data[5]!=SCRIPT_HOST_API || data[6]>1 || data[7]!=SCRIPT_HOST_AQUARIUM ||
        !(data[14] || data[15]) || (data[16] & ~SCRIPT_HOST_PERMISSION_MASK) ||
        data[17] || data[18] || data[19]) return false;
    for (unsigned i=8;i<14;++i)
        if (!((data[i]>='a' && data[i]<='z') || (data[i]>='0' && data[i]<='9'))) return false;
    lua_app_package_t parsed={
        .source=(const char *)data+SCRIPT_HOST_HEADER,.length=size-SCRIPT_HOST_HEADER,
        .revision=(uint16_t)(data[14] | data[15]<<8), .permissions=data[16],
        .engine=data[4], .entry=data[7], .rtc=(data[16]&SCRIPT_HOST_RTC)!=0,
    };
    memcpy(parsed.id,data+8,sizeof(parsed.id));
    if (data[6]) {
        if (parsed.length<3) return false;
        const uint8_t *prefix=(const void *)parsed.source;
        parsed.expanded_length=(size_t)prefix[0] | (size_t)prefix[1]<<8;
        if (!parsed.expanded_length || parsed.expanded_length>LUA_APP_SOURCE_MAX) return false;
        parsed.source+=2;
        parsed.length-=2;
    } else if (memchr(parsed.source,0,parsed.length)) return false;
    *package=parsed;
    return true;
}

bool script_host_unpack(const lua_app_package_t *package, char *dest, size_t size)
{
    if (!package || !dest || size!=package->expanded_length) return false;
    const uint8_t *source=(const void *)package->source;
    size_t read=0,write=0;
    while (read<package->length) {
        uint8_t token=source[read++];
        size_t length=(token&127U)+((token&128U)?3U:1U);
        if (length>size-write) return false;
        if (token&128U) {
            if (package->length-read<2) return false;
            size_t distance=(size_t)source[read] | (size_t)source[read+1]<<8;
            read+=2;
            if (!distance || distance>write) return false;
            for (size_t i=0;i<length;++i) dest[write+i]=dest[write+i-distance];
        } else {
            if (package->length-read<length) return false;
            memcpy(dest+write,source+read,length);
            read+=length;
        }
        write+=length;
    }
    return write==size && !memchr(dest,0,size);
}

static unsigned width(const lua_app_input_t *in) { return in && in->width ? in->width : LUA_APP_WIDTH; }
static unsigned height(const lua_app_input_t *in) { return in && in->height ? in->height : LUA_APP_HEIGHT; }

static inline int append_rect(lua_app_frame_t *frame, int width, int height,
                              unsigned pixel_limit, int x, int y, int w, int h,
                              uint32_t color, bool round)
{
    if (x<0 || y<0 || w<=0 || h<=0 || w>width || h>height || color>0xffffff)
        return SCRIPT_HOST_INVALID;
    if (x>=width || y>=height) return SCRIPT_HOST_OK;
    if (w>width-x) w=width-x;
    if (h>height-y) h=height-y;
    unsigned pixels=(unsigned)(w*h);
    if (frame->count==LUA_APP_SHAPES || pixels>pixel_limit-frame->pixels)
        return SCRIPT_HOST_DRAW_LIMIT;
    frame->scene[frame->count++]=(lua_app_shape_t){x,y,w,h,color,round};
    frame->pixels+=pixels;
    return SCRIPT_HOST_OK;
}

int script_host_rect(const lua_app_input_t *in,lua_app_frame_t *frame,
                     int x,int y,int w,int h,uint32_t color,bool round)
{
    if (!frame) return SCRIPT_HOST_INVALID;
    const unsigned canvas_width=width(in),canvas_height=height(in);
    return append_rect(frame,canvas_width,canvas_height,2U*canvas_width*canvas_height,
                       x,y,w,h,color,round);
}

int script_host_rect_batch(const lua_app_input_t *in,lua_app_frame_t *frame,
                            const lua_app_shape_t *shapes,size_t count)
{
    if (!frame || !shapes || !count || count>SCRIPT_RECT_BATCH_MAX) return SCRIPT_HOST_INVALID;
    const unsigned canvas_width=width(in),canvas_height=height(in);
    const unsigned pixel_limit=2U*canvas_width*canvas_height;
    const unsigned old_count=frame->count,old_pixels=frame->pixels;
    for (size_t i=0;i<count;++i) {
        const lua_app_shape_t *shape=&shapes[i];
        int result=append_rect(frame,canvas_width,canvas_height,pixel_limit,shape->x,shape->y,
                               shape->w,shape->h,shape->color,shape->rounded);
        if (result!=SCRIPT_HOST_OK) {
            frame->count=old_count;
            frame->pixels=old_pixels;
            return result;
        }
    }
    return SCRIPT_HOST_OK;
}

static void put16(uint8_t *p,uint16_t value)
{
    p[0]=value&255U;
    p[1]=value>>8;
}

static int get16(const uint8_t *p)
{
    return (int16_t)(p[0] | p[1]<<8);
}

void script_host_pack_rects(uint8_t *out,const lua_app_shape_t *shapes,size_t count)
{
    for (size_t i=0;i<count;++i,out+=SCRIPT_RECT_WIRE_SIZE) {
        const lua_app_shape_t *s=&shapes[i];
        put16(out,s->x);
        put16(out+2,s->y);
        put16(out+4,s->w);
        put16(out+6,s->h);
        out[8]=s->color&255U;
        out[9]=(s->color>>8)&255U;
        out[10]=s->color>>16;
        out[11]=s->rounded;
    }
}

int script_host_rect_layer(const lua_app_input_t *in,lua_app_frame_t *frame,
                            const uint8_t *data,size_t length,int x,int y,int dx,int dy,unsigned mask)
{
    if (!frame || !data || !length || length%SCRIPT_RECT_WIRE_SIZE ||
        length>SCRIPT_RECT_WIRE_SIZE*SCRIPT_RECT_BATCH_MAX || mask>>(length/SCRIPT_RECT_WIRE_SIZE) ||
        x<INT16_MIN || x>INT16_MAX || y<INT16_MIN || y>INT16_MAX ||
        dx<INT16_MIN || dx>INT16_MAX || dy<INT16_MIN || dy>INT16_MAX)
        return SCRIPT_HOST_INVALID;
    const unsigned canvas_width=width(in),canvas_height=height(in);
    const unsigned pixel_limit=2U*canvas_width*canvas_height;
    const unsigned old_count=frame->count,old_pixels=frame->pixels;
    for (size_t i=0;i<length;i+=SCRIPT_RECT_WIRE_SIZE,mask>>=1) {
        const uint8_t *p=data+i;
        const unsigned color=p[8] | p[9]<<8 | p[10]<<16;
        const bool shifted=mask&1U;
        int result=p[11]>1?SCRIPT_HOST_INVALID:
            append_rect(frame,canvas_width,canvas_height,pixel_limit,
                        x+get16(p)+(shifted?dx:0),y+get16(p+2)+(shifted?dy:0),
                        get16(p+4),get16(p+6),color,p[11]);
        if (result!=SCRIPT_HOST_OK) {
            frame->count=old_count;
            frame->pixels=old_pixels;
            return result;
        }
    }
    return SCRIPT_HOST_OK;
}

bool script_host_decode_rects(script_rect_template_t *out,const uint8_t *data,size_t length,unsigned mask)
{
    if (!out) return false;
    out->count=0;
    if (!data || !length || length%SCRIPT_RECT_WIRE_SIZE ||
        length>SCRIPT_RECT_WIRE_SIZE*SCRIPT_RECT_BATCH_MAX || mask>>(length/SCRIPT_RECT_WIRE_SIZE))
        return false;
    const size_t count=length/SCRIPT_RECT_WIRE_SIZE;
    for (size_t i=0;i<count;++i,data+=SCRIPT_RECT_WIRE_SIZE) {
        if (data[11]>1) return false;
        out->shapes[i]=(lua_app_shape_t){get16(data),get16(data+2),get16(data+4),get16(data+6),
                                        data[8] | data[9]<<8 | data[10]<<16,data[11]};
    }
    out->mask=mask;
    out->count=count;
    return true;
}

int script_host_place_rects(const lua_app_input_t *in,lua_app_frame_t *frame,
                            const script_rect_template_t *layer,int x,int y,int dx,int dy)
{
    if (!frame || !layer || !layer->count || layer->count>SCRIPT_RECT_BATCH_MAX ||
        x<INT16_MIN || x>INT16_MAX || y<INT16_MIN || y>INT16_MAX ||
        dx<INT16_MIN || dx>INT16_MAX || dy<INT16_MIN || dy>INT16_MAX) return SCRIPT_HOST_INVALID;
    const unsigned canvas_width=width(in),canvas_height=height(in);
    const unsigned pixel_limit=2U*canvas_width*canvas_height;
    const unsigned old_count=frame->count,old_pixels=frame->pixels;
    unsigned mask=layer->mask;
    for (size_t i=0;i<layer->count;++i,mask>>=1) {
        const lua_app_shape_t *shape=&layer->shapes[i];
        const bool shifted=mask&1U;
        const int result=append_rect(frame,canvas_width,canvas_height,pixel_limit,
            x+shape->x+(shifted?dx:0),y+shape->y+(shifted?dy:0),shape->w,shape->h,shape->color,shape->rounded);
        if (result!=SCRIPT_HOST_OK) {
            frame->count=old_count;
            frame->pixels=old_pixels;
            return result;
        }
    }
    return SCRIPT_HOST_OK;
}

int script_host_text(const lua_app_input_t *in,lua_app_frame_t *frame,
                     int x,int y,uint32_t color,const char *text,size_t length)
{
    if (!frame || !text || !length || length>32 || memchr(text,0,length) ||
        x<0 || y<0 || (unsigned)x>=width(in) || (unsigned)y>=height(in) || color>0xffffff)
        return SCRIPT_HOST_INVALID;
    if (frame->text_count>=sizeof(frame->texts)/sizeof(frame->texts[0])) return SCRIPT_HOST_DRAW_LIMIT;
    unsigned i=frame->text_count++;
    frame->texts[i].x=x;
    frame->texts[i].y=y;
    frame->texts[i].color=color;
    memcpy(frame->texts[i].text,text,length);
    frame->texts[i].text[length]=0;
    return SCRIPT_HOST_OK;
}

int script_host_sprite(const lua_app_input_t *in,lua_app_frame_t *frame,
                       int x,int y,int w,int h,int scale,uint32_t color,const char *mask,size_t length)
{
    if (x<0 || y<0 || (unsigned)x>=width(in) || (unsigned)y>=height(in) ||
        w<1 || w>16 || h<1 || h>16 || scale<1 || scale>4 || color>0xffffff ||
        !mask || length!=(size_t)(w*h)) return SCRIPT_HOST_INVALID;
    for (size_t i=0;i<length;++i) if (mask[i]!='.' && mask[i]!='#') return SCRIPT_HOST_INVALID;
    for (int row=0;row<h;++row) {
        for (int column=0;column<w;) {
            int first=column;
            if (mask[row*w+column++]!='#') continue;
            while (column<w && mask[row*w+column]=='#') ++column;
            int result=script_host_rect(in,frame,x+first*scale,y+row*scale,
                                        (column-first)*scale,scale,color,false);
            if (result) return result;
        }
    }
    return SCRIPT_HOST_OK;
}

int script_host_store(lua_app_frame_t *frame,unsigned index,bool write,bool recomputable,int32_t *value)
{
    if (!frame || !value || index<1 || index>LUA_APP_SAVE_WORDS) return SCRIPT_HOST_INVALID;
    if (write) {
        frame->state[index-1]=*value;
        const unsigned bit=1U<<(index-1);
        if (recomputable) frame->recomputable_save|=bit;
        else frame->recomputable_save&=~bit;
    } else *value=frame->state[index-1];
    return SCRIPT_HOST_OK;
}

int script_host_send(unsigned permissions,const lua_app_input_t *in,lua_app_frame_t *frame,int32_t value)
{
    if (!in || !frame || !(permissions&SCRIPT_HOST_RTC)) return SCRIPT_HOST_DENIED;
    if (!in->online || value==-1) return SCRIPT_HOST_STALE;
    frame->send=true;
    frame->message=value;
    return SCRIPT_HOST_OK;
}

int64_t script_host_request(unsigned permissions,const lua_app_input_t *in,lua_app_frame_t *frame,
                            uint32_t *sequence,lua_app_action_t action,uint32_t handle)
{
    if (!in || !frame || !sequence || action<LUA_APP_ACCEPT || action>LUA_APP_AI_STOP)
        return SCRIPT_HOST_INVALID;
    unsigned feature=SCRIPT_HOST_RTC;
    if (action==LUA_APP_VIDEO_OFF || action==LUA_APP_VIDEO_ON) feature=SCRIPT_HOST_VIDEO;
    if (action==LUA_APP_TONE) feature=SCRIPT_HOST_AUDIO;
    if (action==LUA_APP_AI_START || action==LUA_APP_AI_STOP) feature=SCRIPT_HOST_AI;
    unsigned capabilities=in->capabilities ? in->capabilities : SCRIPT_HOST_RTC;
    if (!(capabilities&feature)) return SCRIPT_HOST_UNSUPPORTED;
    if (!(permissions&feature) || !in->authorized) return SCRIPT_HOST_DENIED;
    bool approval=action==LUA_APP_ACCEPT || action==LUA_APP_REJECT;
    bool call=action==LUA_APP_MUTE || action==LUA_APP_UNMUTE || action==LUA_APP_LEAVE ||
        action==LUA_APP_VIDEO_OFF || action==LUA_APP_VIDEO_ON;
    if (!handle || handle!=in->consent || action!=in->intent ||
        (approval && handle!=in->invite) || (call && handle!=in->session))
        return SCRIPT_HOST_STALE;
    if (frame->request.ticket) return SCRIPT_HOST_BUSY;
    if (!++*sequence) ++*sequence;
    frame->request=(lua_app_request_t){.action=action,.handle=handle,.ticket=*sequence};
    return *sequence;
}

bool script_host_hit(int x,int y,int left,int top,int w,int h)
{
    return w>0 && h>0 && x>=left && y>=top && (int64_t)x-left<w && (int64_t)y-top<h;
}

unsigned script_host_pointer(script_host_pointer_t *state,unsigned event,unsigned id,
                             int32_t x,int32_t y,unsigned target)
{
    if (event==SCRIPT_TOUCH_DOWN) {
        *state=(script_host_pointer_t){.down_target=target,.id=id,.x=x,.y=y,.active=true};
        return 0;
    }
    if (event==SCRIPT_TOUCH_CANCEL) {
        state->active=false;
        return 0;
    }
    if (!state->active || id!=state->id) return 0;
    int64_t dx=(int64_t)x-state->x,dy=(int64_t)y-state->y;
    if (dx>8 || dx<-8 || dy>8 || dy<-8) state->dragged=true;
    if (event!=SCRIPT_TOUCH_UP) return 0;
    state->active=false;
    return !state->dragged && target==state->down_target ? target : 0;
}


bool script_host_push_touch(script_host_input_queue_t *queue,script_host_touch_t event)
{
    unsigned capacity=sizeof(queue->items)/sizeof(queue->items[0]);
    if (event.kind==SCRIPT_TOUCH_MOVE && queue->count) {
        unsigned last=(queue->head+queue->count-1)%capacity;
        if (queue->items[last].kind==event.kind && queue->items[last].id==event.id) {
            queue->items[last]=event;
            return true;
        }
    }
    if (queue->count==capacity) {
        *queue=(script_host_input_queue_t){0};
        queue->items[queue->count++]=(script_host_touch_t){.kind=SCRIPT_TOUCH_CANCEL,.id=event.id};
        return false;
    }
    queue->items[(queue->head+queue->count++)%capacity]=event;
    return true;
}

bool script_host_take_touch(script_host_input_queue_t *queue,script_host_touch_t *event)
{
    if (!queue->count) return false;
    *event=queue->items[queue->head];
    queue->head=(queue->head+1)%(sizeof(queue->items)/sizeof(queue->items[0]));
    --queue->count;
    return true;
}
