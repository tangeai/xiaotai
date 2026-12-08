#ifndef XIAOTAI_SCRIPT_HOST_H
#define XIAOTAI_SCRIPT_HOST_H

#include "xiaotai_lua_app.h"

enum {
    SCRIPT_HOST_API=1, SCRIPT_HOST_HEADER=20, SCRIPT_HOST_AQUARIUM=1,
    SCRIPT_HOST_LUA=1, SCRIPT_HOST_PYTHON=2,
    SCRIPT_HOST_RTC=1, SCRIPT_HOST_AUDIO=2, SCRIPT_HOST_VIDEO=4,
    SCRIPT_HOST_AI=8, SCRIPT_HOST_EVENTS=16, SCRIPT_HOST_KEYS=32,
    SCRIPT_HOST_PERMISSION_MASK=63,
};

enum {
    SCRIPT_HOST_OK=0, SCRIPT_HOST_DENIED=-1, SCRIPT_HOST_STALE=-2,
    SCRIPT_HOST_BUSY=-3, SCRIPT_HOST_UNSUPPORTED=-4, SCRIPT_HOST_INVALID=-5,
    SCRIPT_HOST_DRAW_LIMIT=-6, SCRIPT_HOST_SUBMITTED=-7, SCRIPT_HOST_OUTCOME_UNKNOWN=-8,
};

enum {SCRIPT_TOUCH_NONE, SCRIPT_TOUCH_DOWN, SCRIPT_TOUCH_MOVE, SCRIPT_TOUCH_UP, SCRIPT_TOUCH_CANCEL};
enum {SCRIPT_START, SCRIPT_RESUME, SCRIPT_PAUSE, SCRIPT_EXIT};
enum {
    SCRIPT_EVENT_CONTACTS=1, SCRIPT_EVENT_INVITE=2, SCRIPT_EVENT_SESSION=4,
    SCRIPT_EVENT_AI=8, SCRIPT_EVENT_LAYOUT=16,
};

typedef struct {
    unsigned kind,id;
    int32_t x,y;
    bool click;
} script_host_touch_t;

typedef struct {
    script_host_touch_t items[8];
    unsigned head,count;
} script_host_input_queue_t;

typedef struct {
    unsigned down_target, id;
    int32_t x, y;
    bool active, dragged;
} script_host_pointer_t;

bool script_host_parse(lua_app_package_t *package, const uint8_t *bytes, size_t size);
bool script_host_unpack(const lua_app_package_t *package, char *out, size_t size);
int script_host_rect(const lua_app_input_t *in, lua_app_frame_t *frame,
                     int x, int y, int w, int h, uint32_t color, bool round);
enum { SCRIPT_RECT_BATCH_MAX=6, SCRIPT_RECT_BATCH_FIELDS=6, SCRIPT_RECT_WIRE_SIZE=12 };
typedef struct {
    lua_app_shape_t shapes[SCRIPT_RECT_BATCH_MAX];
    size_t count;
    unsigned mask;
} script_rect_template_t;
/* Submit an ordered group atomically, with the same clipping and draw limits
 * as individual rectangles. */
int script_host_rect_batch(const lua_app_input_t *in, lua_app_frame_t *frame,
                            const lua_app_shape_t *shapes, size_t count);
void script_host_pack_rects(uint8_t *out,const lua_app_shape_t *shapes,size_t count);
int script_host_rect_layer(const lua_app_input_t *in,lua_app_frame_t *frame,
                            const uint8_t *data,size_t length,int x,int y,int dx,int dy,unsigned mask);
/* Decode once per repeated layer. Invalid input leaves no usable template.
 * Each placement uses the same bounds and rollback as the wire API. */
bool script_host_decode_rects(script_rect_template_t *out,const uint8_t *data,size_t length,unsigned mask);
int script_host_place_rects(const lua_app_input_t *in,lua_app_frame_t *frame,
                           const script_rect_template_t *layer,int x,int y,int dx,int dy);
int script_host_text(const lua_app_input_t *in, lua_app_frame_t *frame,
                     int x, int y, uint32_t color, const char *text, size_t length);
int script_host_sprite(const lua_app_input_t *in, lua_app_frame_t *frame,
                       int x, int y, int w, int h, int scale, uint32_t color,
                       const char *mask, size_t length);
int script_host_store(lua_app_frame_t *frame, unsigned index, bool write, bool recomputable, int32_t *value);
int script_host_send(unsigned permissions, const lua_app_input_t *in,
                     lua_app_frame_t *frame, int32_t message);
int64_t script_host_request(unsigned permissions, const lua_app_input_t *in, lua_app_frame_t *frame,
                            uint32_t *sequence, lua_app_action_t action, uint32_t handle);
bool script_host_push_touch(script_host_input_queue_t *queue,script_host_touch_t event);
bool script_host_take_touch(script_host_input_queue_t *queue,script_host_touch_t *event);
bool script_host_hit(int x, int y, int left, int top, int w, int h);
unsigned script_host_pointer(script_host_pointer_t *state, unsigned gesture, unsigned id,
                             int32_t x, int32_t y, unsigned target);
#endif
