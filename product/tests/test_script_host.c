#include "xiaotai_script_host.h"

#include <assert.h>
#include <string.h>

static void draw_layers(void)
{
    lua_app_frame_t frame={0};
    const lua_app_shape_t shapes[]={{-2,-1,4,2,0x123456,false},{2,3,4,5,0xabcdef,true}};
    uint8_t bytes[2*SCRIPT_RECT_WIRE_SIZE];
    script_host_pack_rects(bytes,shapes,2);
    assert(script_host_rect_layer(NULL,&frame,bytes,sizeof(bytes),10,20,-3,2,2)==SCRIPT_HOST_OK);
    assert(frame.count==2 && frame.pixels==28);
    assert(frame.scene[0].x==8 && frame.scene[0].y==19 && frame.scene[0].color==0x123456);
    assert(frame.scene[1].x==9 && frame.scene[1].y==25 && frame.scene[1].rounded);

    assert(script_host_rect_layer(NULL,&frame,bytes,sizeof(bytes)-1,10,20,0,0,0)==SCRIPT_HOST_INVALID);
    assert(script_host_rect_layer(NULL,&frame,bytes,sizeof(bytes),10,20,0,0,4)==SCRIPT_HOST_INVALID);
    bytes[sizeof(bytes)-1]=2;
    assert(script_host_rect_layer(NULL,&frame,bytes,sizeof(bytes),10,20,0,0,0)==SCRIPT_HOST_INVALID);
    assert(frame.count==2 && frame.pixels==28);

    const lua_app_shape_t fill[]={{0,0,LUA_APP_WIDTH,LUA_APP_HEIGHT,0,false},
                                 {0,0,LUA_APP_WIDTH,LUA_APP_HEIGHT,0,false}};
    script_host_pack_rects(bytes,fill,2);
    assert(script_host_rect_layer(NULL,&frame,bytes,sizeof(bytes),0,0,0,0,0)==SCRIPT_HOST_DRAW_LIMIT);
    assert(frame.count==2 && frame.pixels==28);

    script_rect_template_t prepared;
    script_host_pack_rects(bytes,shapes,2);
    assert(script_host_decode_rects(&prepared,bytes,sizeof(bytes),2));
    lua_app_frame_t direct={0},reused={0};
    for (int x=10;x<310;x+=59) {
        assert(script_host_rect_layer(NULL,&direct,bytes,sizeof(bytes),x,20,-3,2,2)==SCRIPT_HOST_OK);
        assert(script_host_place_rects(NULL,&reused,&prepared,x,20,-3,2)==SCRIPT_HOST_OK);
    }
    assert(direct.count==reused.count && direct.pixels==reused.pixels);
    for (unsigned i=0;i<direct.count;++i) {
        const lua_app_shape_t *a=&direct.scene[i], *b=&reused.scene[i];
        assert(a->x==b->x && a->y==b->y && a->w==b->w && a->h==b->h &&
               a->color==b->color && a->rounded==b->rounded);
    }
    assert(script_host_place_rects(NULL,&reused,&prepared,INT16_MAX+1,20,0,0)==SCRIPT_HOST_INVALID);
    assert(script_host_place_rects(NULL,&reused,&prepared,0,20,-3,2)==SCRIPT_HOST_INVALID);
    assert(reused.count==direct.count && reused.pixels==direct.pixels);
    assert(!script_host_decode_rects(&prepared,bytes,sizeof(bytes)-1,2));
    assert(!script_host_decode_rects(&prepared,bytes,sizeof(bytes),4));
    bytes[sizeof(bytes)-1]=2;
    assert(!script_host_decode_rects(&prepared,bytes,sizeof(bytes),2));
}

int main(void)
{
    draw_layers();
    const uint8_t initial[]={
        'X','S','A','1', 1,1,0,1, 'a','q','u','a','r','m',1,0, 1,0,0,0, 'x',
    };
    uint8_t data[sizeof(initial)];
    memcpy(data,initial,sizeof(data));
    lua_app_package_t pack;
    assert(script_host_parse(&pack,data,sizeof(data)));
    assert(pack.engine==SCRIPT_HOST_LUA && pack.revision==1 && pack.entry==SCRIPT_HOST_AQUARIUM);
    data[4]=2;
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
    assert(!script_host_parse(&pack,data,sizeof(data)));
#else
    assert(script_host_parse(&pack,data,sizeof(data)) && pack.engine==SCRIPT_HOST_PYTHON);
#endif
    data[4]=3;
    assert(!script_host_parse(&pack,data,sizeof(data)));
    data[4]=1;
    data[5]=7;
    assert(!script_host_parse(&pack,data,sizeof(data)));
    data[5]=1;
    data[7]=2;
    assert(!script_host_parse(&pack,data,sizeof(data)));
    data[7]=1;
    data[17]=1;
    assert(!script_host_parse(&pack,data,sizeof(data)));
    script_host_pointer_t pointer={0};
    assert(script_host_pointer(&pointer,SCRIPT_TOUCH_DOWN,1,4,5,1)==0);
    assert(script_host_pointer(&pointer,SCRIPT_TOUCH_UP,1,5,6,1)==1);
    assert(script_host_pointer(&pointer,SCRIPT_TOUCH_DOWN,1,4,5,1)==0);
    assert(script_host_pointer(&pointer,SCRIPT_TOUCH_MOVE,1,40,60,0)==0);
    assert(script_host_pointer(&pointer,SCRIPT_TOUCH_UP,1,5,6,1)==0);
    assert(script_host_pointer(&pointer,SCRIPT_TOUCH_DOWN,1,4,5,1)==0);
    assert(script_host_pointer(&pointer,SCRIPT_TOUCH_CANCEL,1,4,5,1)==0);
    assert(script_host_pointer(&pointer,SCRIPT_TOUCH_UP,1,4,5,1)==0);

    script_host_input_queue_t queue={0};
    script_host_touch_t event;
    assert(script_host_push_touch(&queue,(script_host_touch_t){SCRIPT_TOUCH_DOWN,1,4,5,false}));
    assert(script_host_push_touch(&queue,(script_host_touch_t){SCRIPT_TOUCH_MOVE,1,5,6,false}));
    assert(script_host_push_touch(&queue,(script_host_touch_t){SCRIPT_TOUCH_MOVE,1,6,7,false}));
    assert(script_host_push_touch(&queue,(script_host_touch_t){SCRIPT_TOUCH_UP,1,6,7,true}));
    assert(script_host_take_touch(&queue,&event) && event.kind==SCRIPT_TOUCH_DOWN);
    assert(script_host_take_touch(&queue,&event) && event.kind==SCRIPT_TOUCH_MOVE && event.x==6);
    assert(script_host_take_touch(&queue,&event) && event.kind==SCRIPT_TOUCH_UP && event.click);
    assert(!script_host_take_touch(&queue,&event));
    for (unsigned i=0;i<8;++i)
        assert(script_host_push_touch(&queue,(script_host_touch_t){SCRIPT_TOUCH_DOWN,1,4,5,false}));
    assert(!script_host_push_touch(&queue,(script_host_touch_t){SCRIPT_TOUCH_UP,1,4,5,true}));
    assert(script_host_take_touch(&queue,&event) && event.kind==SCRIPT_TOUCH_CANCEL && !event.click);
    assert(!script_host_take_touch(&queue,&event));
    return 0;
}
