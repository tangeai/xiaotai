#include "xiaotai_script_host.h"
#include <string.h>

bool script_host_parse(lua_app_package_t *package, const uint8_t *data, size_t size)
{
    if (!package || !data || size <= SCRIPT_HOST_HEADER || size > LUA_APP_PACKAGE_MAX ||
        memcmp(data,"XSA1",4) || (data[4]!=SCRIPT_HOST_LUA && data[4]!=SCRIPT_HOST_PYTHON) ||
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

int script_host_rect(const lua_app_input_t *in,lua_app_frame_t *frame,
                     int x,int y,int w,int h,uint32_t color,bool round)
{
    int limit_x=(int)width(in),limit_y=(int)height(in);
    if (!frame || x<0 || y<0 || w<=0 || h<=0 || w>limit_x || h>limit_y || color>0xffffff)
        return SCRIPT_HOST_INVALID;
    if (x>=limit_x || y>=limit_y) return SCRIPT_HOST_OK;
    if (w>limit_x-x) w=limit_x-x;
    if (h>limit_y-y) h=limit_y-y;
    unsigned pixels=(unsigned)(w*h);
    if (frame->count==LUA_APP_SHAPES || pixels>2U*width(in)*height(in)-frame->pixels)
        return SCRIPT_HOST_DRAW_LIMIT;
    frame->scene[frame->count++]=(lua_app_shape_t){x,y,w,h,color,round};
    frame->pixels+=pixels;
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

int script_host_store(lua_app_frame_t *frame,unsigned index,bool write,int32_t *value)
{
    if (!frame || !value || index<1 || index>LUA_APP_SAVE_WORDS) return SCRIPT_HOST_INVALID;
    if (write) frame->state[index-1]=*value;
    else *value=frame->state[index-1];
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
