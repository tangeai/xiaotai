"""Create the diagnostic-only fixture in a staged application tree."""
from pathlib import Path
import re
from extend_hal import ROOT,edit,put
def stage(customer):
    fixtures=ROOT/'tests/hardware'
    ctl=customer/'product/hm/calls'
    for fn in ('local_whip.inc','local_udp.inc','wx_calltest.inc'):
        put(fixtures/fn,ctl/fn)
    bars=[]
    for i in range(4):
        data=(fixtures/f'bars{i}.jpg').read_bytes()
        if len(data)>8192 or data[:2]!=b'\xff\xd8' or data[-2:]!=b'\xff\xd9':raise ValueError('bad fixture')
        bars.append(f'static const uint8_t f{i}[]={{'+','.join(map(str,data))+'};')
    bars.append('static const uint8_t *const ct_patterns[]={f0,f1,f2,f3};')
    bars.append('static const unsigned ct_sizes[]={sizeof(f0),sizeof(f1),sizeof(f2),sizeof(f3)};')
    for width in (192,):
        buf=(fixtures/'square192.jpg').read_bytes()
        k=buf.index(b'\xff\xc0')
        if (len(buf)>13000 or buf[:2]!=b'\xff\xd8' or buf[-2:]!=b'\xff\xd9'
            or int.from_bytes(buf[k+7:k+9],'big')!=width or int.from_bytes(buf[k+5:k+7],'big')!=width):
            raise ValueError('Invalid benchmark JPEG')
        bars.append(f'static const uint8_t ct_rx{width}[]={{'+','.join(map(str,buf))+'};')
    (ctl/'bench_frames.inc').write_text('\n'.join(bars)+'\n',encoding='ascii')
    with (ctl/'tirtc_calls.c').open('a',encoding='utf8') as fp:
        fp.write('\n#include "wx_calltest.inc"\n')
    air=customer/'product/air'
    edit(air/'entry.c','    user_main();','''    extern int air_call_selftest(void);
    int rc=tirtc_port_start();
    if(!rc)rc=air_call_selftest();
    xt->report("diag.ct_result",rc);
    /* Never promote a local test image to a logged-in product. */
    for(;;){
        xt->report("app." XT_VERSION,0);
        xt->report("live.ct.finished",rc);
        xt->sleep_ms(2000);
    }''')
    edit(air/'media_audio.c','a->set_muted(a->context,false)','a->set_muted(a->context,true) /* bench: PA stays muted */')
    edit(air/'media_audio.c','            rc=xt_pcm_push(p,n);','''            rc=xt_pcm_push(p,n);
            extern void air_ct_rendered(const int16_t *,unsigned);
            if(!rc)air_ct_rendered(p,n);''')
    # Keep the hardware capture clock, AEC and level meter. Substitute a
    # deterministic 500 Hz signal just before the real A-law encoder.
    edit(air/'media_audio.c','    if(time_ms)*time_ms=at;', '''    if(!rc&&time_ms&&s->owner==DEMO_AI_AUDIO_OWNER_WECHAT){
        extern void ct_fresh_pcm(int16_t *,unsigned);
        ct_fresh_pcm(pcm,320);
    }
    if(time_ms)*time_ms=at;''')
    port=air/'air_port.c'
    edit(port,'    air_video_drawn(begin,end);','''    extern void air_ct_lcd_mark(unsigned,unsigned);
    air_ct_lcd_mark(end-begin,end-begin);
    air_video_drawn(begin,end);''')
    v=air/'video.c'
    edit(port,'unsigned air_wx_view_side(void){ return AIR_WX_VIEW_SIDE; }',
         '''extern unsigned air_ct_view_width(void);
unsigned air_wx_view_side(void){ return air_ct_view_width(); }''')
    with v.open('a',encoding='utf8') as fp:
        fp.write('''
int air_ct_probe(const uint8_t *jpeg,unsigned n,bool decode){
    unsigned w=0,h=0;
    if(inspect_jpeg(jpeg,n,&w,&h)||w!=192||h!=192)return -1;
    if(!decode)return 0;
    xt_picture_t pic={0};
    return xt_jpeg_receive((uint8_t*)jpeg,n,decoded,MAX_PIXELS,&pic) ||
           !pic.pixels || pic.w!=192 || pic.h!=192;
}
''')
    edit(v,'int z=present(frame,wx&&!incoming,gen,&outcome);',
           '''extern bool air_ct_view_turn(void);
    int z=present(frame,wx&&(!incoming||air_ct_view_turn()),gen,&outcome);''')
    edit(v,'static void session(uint32_t gen,','extern void air_ct_mark(unsigned stage);\nstatic void session(uint32_t gen,')
    edit(v,'int rc=wx?air_square_open(width,height,quality):v->open(width,height,quality);','int rc=wx?air_square_open(width,height,quality):v->open(width,height,quality);\n    unsigned encoded=0;')
    edit(v,'            rc=xt_camera_start_oriented(AIR_CAM_ANGLE);','            air_ct_mark(10);\n            rc=xt_camera_start_oriented(AIR_CAM_ANGLE);')
    edit(v,'xt->report("live.video.camera",rc);if(rc)break;', '''xt->report("live.video.camera",rc);if(rc)break;
            air_ct_mark(11);''')
    edit(v,'            int code=deferred?0:(wx?air_square_encode(&j):v->encode(&j));','''            air_ct_mark(12);
            int code=deferred?0:(wx?air_square_encode(&j):v->encode(&j));
            if(!deferred&&!code){air_ct_mark(13);encoded++;}''')
    edit(v,'            if(code!=1){','''            if(code!=1){'''+'''
                if(!deferred&&!code)air_ct_mark(14);''')
    edit(v,'                if(code==-608)', '''                if(!deferred&&!code)air_ct_mark(15);
                if(encoded==30)air_ct_mark(16);
                if(code==-608)''')
