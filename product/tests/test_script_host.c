#include "xiaotai_script_host.h"

#include <assert.h>
#include <string.h>

int main(void)
{
    const uint8_t initial[]={
        'X','S','A','1', 1,1,0,1, 'a','q','u','a','r','m',1,0, 1,0,0,0, 'x',
    };
    uint8_t data[sizeof(initial)];
    memcpy(data,initial,sizeof(data));
    lua_app_package_t pack;
    assert(script_host_parse(&pack,data,sizeof(data)));
    assert(pack.engine==SCRIPT_HOST_LUA && pack.revision==1 && pack.entry==SCRIPT_HOST_AQUARIUM);
    data[4]=2;
    assert(script_host_parse(&pack,data,sizeof(data)) && pack.engine==SCRIPT_HOST_PYTHON);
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
