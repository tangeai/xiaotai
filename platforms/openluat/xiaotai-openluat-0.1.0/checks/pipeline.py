"""Run the unmodified, released ARM worker, both UI buffers, LVGL, touch and
LCD sink together. The only media is a generated moving four-colour chart."""
import sys,types,hashlib
from pathlib import Path
q=Path(__file__).resolve().parent
tests=q.parent/'openkit/tests'
sys.path.insert(0,str(tests))
ui=types.ModuleType('panel_harness')
front=(tests/'ui_replay.py').read_text(encoding='utf8').split("if __name__=='__main__' and '--hm'")[0]
exec(compile(front,'panel_replay','exec'),ui.__dict__)
print('Image',hashlib.sha256(ui.image).hexdigest())
for key in ('vPortEnterCritical','vPortExitCritical'):
    if key in ui.sym:ui.hook(ui.sym[key],ui.null)
import behavior_replay
task=behavior_replay.check(ui.m,ui.sym,ui.hook)
"""Run the actual ARM video worker, replacing the camera, JPEG hardware, UI
consumer and network. Frames use synthetic headers and color codes, not media.
No user account, network, board or camera is accessed.
"""
import struct

def check(ui,video_task,timing=False):
    ec=dc=0
    ready=[]
    last_sleep=[5]
    from native_test import UC_ARM_REG_SP, UC_ARM_REG_PC, UC_ARM_REG_LR
    u,sym,call=ui.m.u,ui.sym,ui.m.call
    def stub(name,func):
        if '__wrap_'+name in ui.sym:name='__wrap_'+name
        ui.hook(sym[name],func)
    def w(ptr,n):
        u.mem_write(ptr,struct.pack('<I',n))
    def ptr(x):
        return struct.unpack('<I',u.mem_read(x,4))[0]
    xt=ptr(sym['xt'])
    base=0x20037000
    cam=base+128
    codec=base+256
    w(xt+8*4,cam)
    w(xt+11*4,codec)
    def func(table,index,fn):
        pos=table+64+index*4
        u.mem_write(pos,b'\x70\x47')
        w(table+index*4,pos|1)
        ui.hook(pos,fn)
    events=[]
    sent=[]
    drawn=[]
    busy=False
    queued=0
    started=False
    def event(name):
        def operation(*_):
            events.append(name)
            return 0
        return operation
    def native_start(*_):
        raise AssertionError('All Air camera owners must use the oriented capture path')
    def or_start(degrees,*_):
        assert owner in (2,3,4) and degrees==180, (owner,degrees)
        return event('power')()
    stub('xt_camera_start_oriented',or_start)
    func(cam,1,native_start)
    func(cam,2,event('off'))
    dimensions=[]
    qualities=[]
    fail_quality=False
    def opened(x,y,q,_):
        assert (x,y)==(192,192),(owner,x,y)
        if events and events[-1]=='power':
            assert owner==2 and 9<=q<=32,(owner,x,y,q)
            if fail_quality and q!=18:
                return -604
        else:
            assert q==(18 if owner==2 else 50),(owner,x,y,q)
            events.append('open')
        qualities.append(q)
        dimensions.append((x,y))
        return 0
    func(codec,2,opened)
    encodes=[]
    simulated_bytes=128
    def encode(address,*_):
        encodes.append(ui.now)
        if timing:ui.now+=ec+(4 if len(encodes)%4==0 else 0)
        assert events[-1]=='power'
        u.mem_write(address,struct.pack('<IIHHIII',base+960,simulated_bytes,*dimensions[-1],250,7000,2000))
        return 0
    stub('air_square_open',opened)
    stub('air_square_encode',encode)
    stub('air_square_close',lambda *_:0)
    func(codec,3,encode)
    func(codec,5,event('close'))
    stub('liot_xPortGetFreeHeapSize',lambda *_:0x100000)
    stub('liot_xPortGetMaximumFreeBlockSize',lambda *_:0x40000)
    def buffer_used(o,g,out,_):
        assert (o,g)==(owner,generation)
        w(out,queued)
        return 0
    stub('demo_tirtc_get_send_buffer_used',buffer_used)
    if 'demo_tirtc_video_send_monitor_start' in sym:
        stub('demo_tirtc_video_send_monitor_start',lambda *_:0)
        stub('demo_tirtc_get_video_send_stats',lambda *_:1)
    def send(o,g,fmt,data):
        assert (o,g)==(owner,generation)
        sid,media,flags,zero,ts,n=struct.unpack('<4B2I',u.mem_read(fmt,12))
        assert (sid,media,flags,zero,ts,n)==(1 if o==2 else 11,65,1,0,((encodes[-1] if timing else ui.now)-2)&0xffffffff,simulated_bytes)
        sent.append(ui.now)
        return n
    stub('demo_tirtc_send_video',send)
    def colors(x,y):
        return (1 if x<width//2 else 2)+(0 if y<height//2 else 2)
    decodes=[]
    def decode(p,n,out,maxpix):
        decodes.append(ui.now)
        if timing:ui.now+=dc+(4 if len(decodes)%6==0 else 0)
        assert n==len(inbound) and bytes(u.mem_read(p,n))==inbound
        assert maxpix>=width*height and bytes(u.mem_read(p+n,32))==bytes(32)
        dst=ptr(u.reg_read(UC_ARM_REG_SP))
        u.mem_write(dst,struct.pack('<IHHII',out,width,height,3000,0))
        half=width//2
        row=lambda a,b: struct.pack('<H',a)*half+struct.pack('<H',b)*half
        u.mem_write(out,row(1+tag,2+tag)*(height//2)+row(3+tag,4+tag)*(height//2))
        return 0
    stub('xt_jpeg_receive',decode)
    # Run up to the next 1-5 ms wait. Save the worker stack across scheduler turns.
    suspended=[]
    def wait(_,timeout,*_more):
        nonlocal started
        if timeout==0:
            return 0
        if timeout>1000 and not started:
            started=True
            return 0
        if 1<=timeout<=5:
            last_sleep[0]=timeout
            sp=u.reg_read(UC_ARM_REG_SP)
            assert 0x200e0000<=sp<0x200efff0
            suspended.append((u.context_save(),sp,bytes(u.mem_read(sp,0x200efff0-sp))))
        else:
            assert timeout>1000
        u.reg_write(UC_ARM_REG_LR,0x200f0001)
        return 0
    stub('liot_rtos_semaphore_wait',wait)
    stub('liot_rtos_mutex_lock',lambda *_:0)
    ui.m.syms['_video_test_entry']=video_task
    def begin():
        nonlocal started
        assert not suspended
        started=False
        call('_video_test_entry',0)
    def pump(elapsed=150):
        from native_test import UC_ARM_REG_R0
        ui.now=(ui.now+elapsed)&0xffffffff
        state,sp,stack=suspended.pop()
        u.mem_write(sp,stack)
        u.context_restore(state)
        u.reg_write(UC_ARM_REG_R0,0)
        u.emu_start(u.reg_read(UC_ARM_REG_LR)|1,0x200f0000,count=30000000)
        assert u.reg_read(UC_ARM_REG_PC)==0x200f0000
    def inject(x=320,y=240,mode='ok',pts=None):
        nonlocal width,height,inbound
        width,height=x,y
        # Minimal SOF and SOS metadata. The mocked codec supplies marked corners.
        data=(b'\xff\xd8\xff\xc0'+struct.pack('>HBHHB',17,8,height,width,3)+
              b'\x01\x22\x00\x02\x11\x01\x03\x11\x01'+
              b'\xff\xda\x00\x0c\x03\x01\x00\x02\x11\x03\x11\x00\x3f\x00'+
              b'\x31\x32\x33\x34\x35\x36\x37\x38\xff\xd9')
        if mode=='progressive':data=data[:3]+b'\xc2'+data[4:]
        if mode=='cut':data=data[:-4]
        if mode=='padding':data+=bytes(16)
        sid=1 if owner==2 else 11
        if mode=='wrong': sid=11 if sid==1 else 1
        hd=struct.pack('<4B2I',sid,65,1,0,ui.now if pts is None else pts,65537 if mode=='big' else len(data))
        u.mem_write(base+512,hd+data)
        call('tirtc_video_receive',generation-int(mode=='stale'),base+512,base+524)
        if mode not in ('stale','big','wrong'):
            inbound=data
    def snapshot():
        call('tirtc_video_get_snapshot',base+1200)
        return struct.unpack('<4I',u.mem_read(base+1200,16))
    generation=63
    owner=2
    incoming=True
    width,height,inbound=0,0,b''
    begin()
    assert call('tirtc_video_is_stopped',63) and events==['open','close'],events
    ui.step(2);assert not call('tirtc_ui_video_frame_waiting')
    def panel_point(x,y):
        return struct.unpack_from('<H',ui.screen,((479-x)*320+y)*2)[0]
    def ui_call(newstate):
        p=0x0c600000
        u.mem_write(p,struct.pack('<BB2xIII3B',newstate,1,generation,0,ui.now,int(incoming),1,1)+bytes(520))
        assert call('tirtc_ui_publish_call',p)==0
    # After USB temporarily disappears, the last two completed sessions
    # must still be identifiable by direction and a per-boot counter.
    metrics=[]
    def record(p,n,*_):
        label=bytes(u.mem_read(p,48)).split(b'\0')[0].decode('ascii')
        if label.startswith('live.view.'):metrics.append((label[10:],n))
        return 0
    state=[0]
    def call_state(p,*_):
        u.mem_write(p,bytes([state[0]]))
        return 0
    stub('tirtc_calls_get_snapshot',call_state)
    report_addr=0x20031800
    u.mem_write(report_addr,b'\x70\x47');w(xt+2*4,report_addr+1)
    ui.hook(report_addr,record)
    for index in range(6):
        size=((320,240),(256,192),(192,192))[index//2]
        generation=350+index
        owner=2
        incoming=(index%2==0)
        events.clear();sent.clear();decodes.clear()
        ui_call(2 if incoming else 1);ui.step(3)
        assert u.mem_read(sym['ui_page'],1)[0]==10
        ui_call(4)
        if index>1:ui.step(3)
        assert call('tirtc_video_start',2,generation,1,int(incoming))==0
        slots=set()
        for i in range(18):
            tag=(index*20+i+1)*128
            back=call('air_video_back_buffer')
            assert back
            slots.add(back)
            inject(*size)
            if i==0:begin()
            else:pump(135)
            assert call('tirtc_ui_video_frame_waiting') and not call('air_video_back_buffer')
            if i==4:
                # A slow display cannot be bypassed. A waiting frame must not tear.
                prev=tag
                tag=0x5000
                inject(*size);pump(135)
                assert len(decodes)==i+1 and not call('air_video_back_buffer')
                tag=prev
            ui.step(2)
            assert call('air_video_back_buffer')!=back
            assert not call('tirtc_ui_video_frame_waiting')
            assert call('air_call_controls_visible')
            expect=(1,2,3,4) if incoming else (3,1,4,2)
            corners=tuple(panel_point(x,y)-tag for y in (16,303) for x in (16,303))
            assert corners==expect,(index,i,corners,expect)
            assert all(panel_point(x,y) not in range(tag+1,tag+5) for x,y in
                       ((15,16),(16,15),(304,303),(303,304))),(index,i,'outside')
            if i==8:
                (ui.report/('panel%d.rgb565'%index)).write_bytes(bytes(ui.screen))
            assert call('air_call_screen_count')==i+1,(index,i,call('air_call_screen_count'))
            if i in (8,14):
                ui.press(110,90)
                assert call('air_call_controls_visible')
                ui.press(124,115)
                assert call('air_call_controls_visible')
                assert tuple(panel_point(x,y)-tag for y in (16,303) for x in (16,303))==expect
        assert len(slots)==2
        call('tirtc_video_stop',generation);pump(5)
        assert call('tirtc_video_is_stopped',generation)
        ui_call(5);ui.step(3)
        assert u.mem_read(sym['ui_page'],1)[0]==11
        ui_call(0);ui.goto(0);ui.step(3)
        print(index+1,'incoming' if incoming else 'outgoing',size,len(decodes),'changing pictures, two buffers, GUI, no lost first image, hardware stubs only',flush=True)
    ui.now+=5500
    state[0]=4
    call('air_video_replay_idle')
    assert not metrics,metrics
    state[0]=5
    def retained():
        metrics.clear()
        call('air_video_replay_idle')
        assert metrics and metrics[0][0]=='id' and metrics[-1]==('done',metrics[0][1]),metrics
        row=dict(metrics)
        assert len(row)==len(metrics)
        assert row['rx']==row['lcd']==row['measured']==18,row
        assert row['in']==19 and row['first_w']==192 and row['first_h']==192,row
        assert row['worst_src']+row['worst_remain']-row['worst_before']==row['lcd_gap'],row
        assert sum(row['worst_'+k] for k in ('q','dec','pack','ui','lcd'))==row['worst_remain'],row
        assert row['first_lcd']>=row['first_post']>=row['first_dec']>=row['first_take']>=row['first_in']
        return row
    outgoing=retained()
    incoming=retained()
    assert outgoing['incoming']==0 and incoming['incoming']==1 and outgoing['id']==incoming['id']+1
    metrics.clear();call('air_video_replay_idle');assert not metrics
    ui.now+=11000;assert outgoing==retained() and incoming==retained()
    print('OK two post-call snapshots, deadline, direction, completed LCD counts and longest-gap decomposition')
    print('PASS 6 sessions, 108 received charts, all four corners and display completion counts')
check(ui,task)
