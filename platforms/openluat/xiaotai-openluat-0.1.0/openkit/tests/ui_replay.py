"""Replay the real ARM UI binary, replacing only hardware and RTOS services.
No modem or camera. Uses the verified app plus AP ELF, exports RGB565 frames."""
import sys,io,struct,zlib,json
from pathlib import Path
work=Path(sys.argv[1]);ver=sys.argv[2]
sys.path[:0]=[str(work/'test-env'),str(work.parent/'customer/tools')]
from native_test import Machine,ELFFile,UC_HOOK_CODE,UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3,UC_ARM_REG_SP,UC_ARM_REG_PC,UC_ARM_REG_LR
from images import pkg_read,check_app,HEAD,APP_XIP
b=work/'dist/base';a=work/'dist'/ver
report=work/'ui-replay'/ver;report.mkdir(parents=True,exist_ok=True)
api=json.loads((b/'runtime-api.json').read_bytes());image=(a/'xiaotai-app.bin').read_bytes()
check_app(image,api)
m=Machine((b/'debug/airbase.elf').read_bytes(),pkg_read((b/'airbase.binpkg').read_bytes())['AP'])
u=m.u
elf=ELFFile(io.BytesIO((a/'xiaotai.elf').read_bytes()))
sym={s.name:int(s['st_value']) for s in elf.get_section_by_name('.symtab').iter_symbols() if s.name}
m.syms.update(sym)
u.mem_write(APP_XIP,image)
lma,ds,bo,bs=HEAD.unpack_from(image)[7:11]
u.mem_write(api['ram'],image[64+lma:64+lma+ds]);u.mem_write(api['ram']+bo,bytes(bs))
def p32(i):return struct.pack('<I',i)
def hook(pos,cb):
    def inner(uc,addr,n,user):
        v=cb(*(uc.reg_read(r) for r in (UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3)))
        uc.reg_write(UC_ARM_REG_R0,(v or 0)&0xffffffff)
        uc.reg_write(UC_ARM_REG_PC,uc.reg_read(UC_ARM_REG_LR))
    return u.hook_add(UC_HOOK_CODE,inner,begin=pos&~1,end=pos&~1)
settings=a/'modes.json'
rotate=json.loads(settings.read_bytes())['rotate180'] if settings.exists() else False
screen=bytearray(480*320*2)
def flush(x,y,w,h):
    assert 0<=x<x+w<=320 and 0<=y<y+h<=480
    ptr,=struct.unpack('<I',u.mem_read(u.reg_read(UC_ARM_REG_SP),4))
    data=u.mem_read(ptr,w*h*2)
    if rotate:
        x,y=320-x-w,480-y-h
        # Invert panel mounting to inspect it as the human using it.
        data=struct.pack('<%dH'%(w*h),*reversed(struct.unpack('<%dH'%(w*h),data)))
    for j in range(h):
        k=((y+j)*320+x)*2
        screen[k:k+w*2]=data[j*w*2:(j+1)*w*2]
def frame(name):
    def chunk(kind,data):
        return struct.pack('>I',len(data))+kind+data+struct.pack('>I',zlib.crc32(kind+data))
    raw=bytearray()
    pixels=struct.unpack('<153600H',screen)
    for y in range(320):
        raw.append(0)
        for x in range(480):
            c=pixels[(479-x)*320+y]
            raw.extend(((c>>11)*255//31,((c>>5)&63)*255//63,(c&31)*255//31))
    assert len(set(pixels))>=10
    (report/(name+'.png')).write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',480,320,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b''))
touch=None;now=0
def init_touch(w,h,*_):
    u.mem_write(w,struct.pack('<H',320));u.mem_write(h,struct.pack('<H',480))
def read_touch(x,y,*_):
    if touch is None:return 0
    if touch=='missing':return -1
    if touch=='error':return -3
    a,b=touch
    assert 0<=a<320 and 0<=b<240,(a,b)
    px,py=(b*320+239)//240,479-(a*480+319)//320
    if rotate:px,py=319-px,479-py
    u.mem_write(x,struct.pack('<H',px));u.mem_write(y,struct.pack('<H',py))
    return 1
for key,cb in dict(xQueueCreateMutex=lambda *_:1,xQueueGenericReceive=lambda *_:1,xQueueGenericSend=lambda *_:1,xt_input_init=init_touch,xt_input_read=read_touch).items():
    hook(sym[key],cb)
def null(*_):return 0
if 'xt_trace_point' in sym:hook(sym['xt_trace_point'],null)
v=0x20031000
u.mem_write(v,bytes(u.mem_read(m.syms['xt_services'],52)))
for i,cb in [(2,null),(3,null),(4,lambda *_:now),(5,null),(6,flush),(7,null),(10,null)]:
    addr=v+0x100+i*4;u.mem_write(addr,b'\x70\x47')
    u.mem_write(v+i*4,p32(addr|1));hook(addr,cb)
u.mem_write(sym['xt'],p32(v))
def step(n=3):
    global now
    for _ in range(n):
        now+=36;m.call('air_ui_step')
def checked(name,page):
    step()
    cur=u.mem_read(sym['ui_page'],1)[0];print(name,cur,flush=True)
    frame(name)
    assert cur==page,(cur,page)
def press(x,y):
    global touch
    touch=(x,y);step(2);touch=None;step(2)
def goto(page):
    assert m.call('tirtc_ui_request_page',page)==0
assert m.call('air_ui_open')==0
checked('home',0)
if __name__=='__main__' and '--hm' in sys.argv[3:]:
    for key in ('vPortEnterCritical','vPortExitCritical'):
        if key in sym:hook(sym[key],null)
    import hm_replay
    hm_replay.run(sys.modules[__name__],sys.argv[4:])
    raise SystemExit(0)
press(298,17);checked('menu',2)
press(75,170);checked('settings',7)
for name,x,y,page in [('network',73,215,8),('expressions',210,176,5),('contacts',123,64,3),('status',216,215,12),('room',130,106,13)]:
    goto(2);step()
    press(x,y);checked(name,page)
goto(0);now+=2800;step();press(19,117);checked('clock',1)
if 'tirtc_video_profile_json' in sym:
    # Exercise both import paths. Under LTO the library inlines sha256_hmac.
    # SDK v2.6.3 uses 9 for SHA-256 and the AP and HM headers use 6.
    if 'air_md_from_base' in sym:
        native=m.call('air_md_from_base',6)
        assert native and m.call('mbedtls_md_info_from_type',9)==native
        assert not m.call('mbedtls_md_info_from_type',77)
        print('TiRTC digest ABI OK',flush=True)
    if 'air_echo_apply' in sym:
        import echo_replay
        echo_replay.check(m,sym)
    payload=m.call('tirtc_video_profile_json')
    ad=json.loads(bytes(u.mem_read(payload,2048)).split(b'\0',1)[0])
    voip=ad['profiles']['voip']
    assert (voip['screen_width'],voip['screen_height'])==(192,192)
    assert voip['down_audio_mt']=='alaw' and voip['down_video_mt']=='mjpeg'
    assert abs(voip['aspect_ratio']-1)<.00001
    assert ad['profiles']['call']['up_audio_mt']==['opus','alaw']
    web=ad['profiles']['stream']
    assert (web['up_audio_streamid'],web['up_video_streamid'],web['down_audio_streamid'])==(10,11,14)
    assert not web['down_video_mt'] and web['up_video_mt']==['mjpeg']
    assert web['camera_rotation']==90 and not (web['hor_mirror'] or web['vert_mirror'])
    assert web['up_audio_mt']==['alaw'] and web['audio_rate']==8000
    assert all(ad['profiles'][name]['camera_rotation']==0 for name in ('call','voip'))
    print('ARM VIEW rotation 90 only; media streams 10/11/14 and voice rate OK',flush=True)
    assert ad['profiles']['call']['down_audio_mt']==['opus','alaw']
    print('WX profile square 192, device Opus/A-law and web stream contracts OK',flush=True)
    for name in ('vPortEnterCritical','vPortExitCritical'):
        if name in sym:hook(sym[name],null)
    # All identities and frames in this process are synthetic, no RTC is started.
    mem=0x0c600000
    def write_s(offset,string):
        u.mem_write(mem+offset,string.encode('utf8')+b'\0')
    def publish(name):
        assert m.call('tirtc_ui_publish_'+name,mem)==0
    def ai(state,text):
        u.mem_write(mem,bytes(6200))
        u.mem_write(mem,bytes([int(state!=0),1,1,1,state,8,9,30]))
        write_s(8,text)
        if state==3:write_s(128,'你好，我是小钛。')
        publish('ai')
    goto(0);step()
    for state,key,label in [(1,'listening','正在聆听'),(2,'thinking','正在思考'),(3,'speaking','正在回答')]:
        ai(state,label);checked(key,0)
    press(156,118)
    assert m.call('tirtc_keys_poll_ai_press',now)==1
    assert m.call('tirtc_keys_poll_ai_press',now)==0
    ai(0,'');step()
    def call(state,video,rev):
        u.mem_write(mem,bytes(512))
        u.mem_write(mem,struct.pack('<BB2xIII3B',state,video,1,32 if state==4 else 0,rev,1,0,video))
        write_s(24,'fixture');write_s(120,'微信测试')
        publish('call')
    call(2,1,1);goto(10);checked('incoming',10)
    call(4,0,2);checked('audio',10)
    call(4,1,3);step()
    frame('video-wait')
    bars=[0xf800,0x07e0,0x001f,0xffff]
    def rgb(x,y):
        return struct.unpack_from('<H',screen,((479-x)*320+y)*2)[0]
    # Verify new pixels on every refresh. Repeating a single pattern can miss
    # the regression where the first remote picture remains latched forever.
    for i in range(9):
        offset=i%4
        values=bars[offset:]+bars[:offset]
        u.mem_write(mem,b''.join(struct.pack('<H',col)*80 for col in values)*240)
        assert m.call('tirtc_ui_publish_frame',mem,320,240)==0
        step()
        actual=[rgb(120+j*80,160) for j in range(4)]
        assert actual==values,('stalled LCD',i,actual,values)
        assert m.call('tirtc_ui_video_frame_waiting')==0
        if not i:
            frame('first-video')
            first=bytes(screen)
    print('Nine changing QVGA frames reached the ARM LCD output',flush=True)
    checked('video',10)
    for image in (first,screen):
        def at(x,y):
            return struct.unpack_from('<H',image,((479-x)*320+y)*2)[0]
        for x in range(320):
            assert all(at(80+x,40+y)==bars[x//80] for y in range(240)),('video rectangle',x)
    assert m.call('air_call_controls_visible')
    press(142,116)
    assert m.call('air_call_controls_visible')
    frame('video-controls')
    for y in (0,78,176,239):
        assert all(rgb(80+x,40+y)==bars[x//80] for x in range(320)),('video shifted',y)
    now+=4150;step()
    assert m.call('air_call_controls_visible')
    assert bytes(screen)==first, 'static video or controls changed after 4s'
    press(140,80)
    assert m.call('air_call_controls_visible') and bytes(screen)==first
    # A 2D field catches transposition, wrong rotation, a repeated row
    # and the final partial DMA stripe. The capture normalizes mounting.
    fixture=tuple(((x*113)^(y*193))&65535 for y in range(240) for x in range(320))
    u.mem_write(mem,struct.pack('<76800H',*fixture))
    assert m.call('tirtc_ui_publish_frame',mem,320,240)==0
    step()
    def verify_field():
        for x in range(320):
            for y in range(240):
                expected=fixture[y*320+x]
                assert rgb(80+x,40+y)==expected,('call panel XY',x,y,rgb(80+x,40+y),expected)
    verify_field()
    # Give the first frame and new session to the GUI on the same tick.
    for incoming in (0,1):
        u.mem_write(mem,struct.pack('<BB2xIII3B',4,1,6+incoming,1,64+incoming,incoming,0,1)+bytes(512))
        publish('call')
        u.mem_write(mem,struct.pack('<76800H',*fixture))
        assert m.call('tirtc_ui_publish_frame',mem,320,240)==0
        step()
        assert m.call('air_call_controls_visible')
        verify_field()
        assert not m.call('tirtc_ui_video_frame_waiting')
    # A notice on the top layer must not hide either the new or next frame.
    u.mem_write(mem,'设备测试'.encode('utf8')+b'\0')
    m.call('ui_notice',mem)
    for col in (0x1234,0xbaca):
        u.mem_write(mem,struct.pack('<H',col)*76800)
        assert m.call('tirtc_ui_publish_frame',mem,320,240)==0
        step()
        assert all(rgb(x,y)==col for x in (80,140,399) for y in (40,130,279))
        assert m.call('air_call_controls_visible')
    frame('video-notice')
    now+=2500;step()
    assert rgb(80,40)==rgb(399,279)==0xbaca
    print('Top-layer notice coexists with new frames and does not freeze playback',flush=True)
    print('First and subsequent pictures, both directions, all 76800 physical pixels and permanent controls OK',flush=True)
    # The rectangular 320x240 branch above is for device calls. Exercise
    # the WeChat branch via both directions and a changing colour chart.
    for incoming in (1,0):
        u.mem_write(mem,struct.pack('<BB2xIII3B',4,1,42+incoming,32,128+incoming,incoming,1,1)+bytes(512))
        publish('call');step()
        frame('square-wait')
        for j in range(4):
            order=bars[j:]+bars[:j]
            u.mem_write(mem,b''.join(struct.pack('<H',col)*48 for col in order)*192)
            assert m.call('tirtc_ui_publish_frame',mem,192,192)==0
            step(2)
            assert m.call('air_call_controls_visible')
            side=m.call('air_wx_view_side'); start=(320-side)//2
            for y in (start, 160, start+side-1):
                assert all(rgb(start+i,y)==order[4*i//side] for i in range(side)), ('WX coverage',incoming,j,y)
            assert not m.call('tirtc_ui_video_frame_waiting')
            if j==0:
                frame('square-in' if incoming else 'square-out')
                press(140,100)
                assert m.call('air_call_controls_visible')
        u.mem_write(mem,'设备测试'.encode('utf8')+b'\0');m.call('ui_notice',mem);step()
        assert all(rgb(start+i,160)==order[4*i//side] for i in range(side))
        assert m.call('air_call_controls_visible')
        frame('square-notice')
        now+=2500;step()
    print('WX square controls, notification, coverage and fresh incoming/outgoing frames OK')
    if __name__=='__main__':
        from air_view_replay import check
        check(m,u,rgb,rotate)
    assert m.call('tirtc_ui_publish_frame',mem,321,240)==0xfffffffe
    assert m.call('tirtc_ui_publish_frame',mem,320,241)==0xfffffffe
    assert m.call('tirtc_ui_publish_frame',0,0,0)==0
    call(5,1,4);goto(11);checked('result',11)
    call(0,0,5);goto(0);step()
    goto(9);checked('binding',9)
    assert m.call('tirtc_ui_request_page',16)==0xfffffffe # recorder gated by a hold, never by navigation
    goto(0);step()
    for key,y in [(0,70),(0,167),(319,130)]:
        touch=(key,y);step(2)
        assert m.call('tirtc_keys_poll',now)==0 and not m.call('tirtc_keys_poll_ai_press',now)
        assert not m.call('tirtc_keys_ai_held',now+1600)
        touch=None;step()
    goto(0);step()
    print('Full touch surface, no old edge key events, active face interrupt OK')
    # Model the storage backend preparing a recording. No file, mic or network.
    def rec_view(ptr,*_):
        u.mem_write(ptr,struct.pack('<B3x4I',2,3,3,0,3000)+bytes(60))
    hook(sym['rec_open'],null);hook(sym['rec_view'],rec_view)
    m.call('tirtc_ui_recorder_hold',0)
    checked('recorder',16)
print('UI replay OK',report)
