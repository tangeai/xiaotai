"""Run the actual ARM video worker, replacing the camera, JPEG hardware, UI
consumer and network. Frames use synthetic headers and color codes, not media.
No user account, network, board or camera is accessed.
"""
import struct
from media_contract import media_contract

def check(ui,video_task,timing=False):
    contract = media_contract(ui.ver)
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
        assert (x,y)==((192,192) if owner==2 else (320,240)),(owner,x,y)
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
        u.mem_write(out,row(1,2)*(height//2)+row(3,4)*(height//2))
        return 0
    stub('xt_jpeg_receive',decode)
    def display(p,x,y,_):
        if not p:
            assert x==y==0
            events.append('clear')
            return 0
        assert (x,y)==((288,288) if owner==2 else (320,240)),(owner,x,y)
        pixels=struct.unpack('<%dH'%(x*y),u.mem_read(p,x*y*2))
        turn=(owner==2 and not incoming)
        a,b=(height,width) if turn else (width,height)
        # Compute the upright crop independently and inspect the wire buffer.
        scale=max(x/a,y/b)
        for iy in (0,21,59,y//2-1,y//2,y-37,y-18,y-1):
            for ix in (0,36,79,x//2-1,x//2,x-80,x-34,x-1):
                sx=int(a/2+(ix+.5-x/2)/scale)
                sy=int(b/2+(iy+.5-y/2)/scale)
                value=colors(sy,height-1-sx) if turn else colors(sx,sy)
                index=(ix if ui.rotate else x-1-ix)*y+(y-1-iy if ui.rotate else iy)
                assert pixels[index]==value,(width,height,turn,ix,iy,pixels[index],value)
        drawn.append((width,height))
        if timing:ready.append(ui.now)
        return 0
    stub('tirtc_ui_publish_frame',display)
    stub('tirtc_ui_video_frame_waiting',lambda *_:int(busy))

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
    assert call('tirtc_video_is_stopped',63) and events==['open','close','clear'],events
    if timing:
        # Independent timing fixtures. Hardware completion costs are inputs
        # to a scheduling test, never interpreted as real elapsed board time.
        from statistics import mean
        owner,incoming=2,True
        for case,(ec,dc,busy_ms) in enumerate([(25,18,42),(36,24,60),(44,26,80),(40,32,120)]):
            events.clear();sent.clear();drawn.clear();decodes.clear();encodes.clear();ready.clear()
            ui.now=1000
            generation=190+case
            assert call('tirtc_video_start',2,generation,1,1)==0
            begin()
            next_picture=ui.now+10
            seq=0
            while ui.now<9500:
                # The callback cadence is independent of the display loop.
                # Short bursts and a 310 ms input gap are deliberately injected.
                while next_picture<=ui.now:
                    inject(320,240,pts=(seq*100)&0xffffffff)
                    seq+=1
                    next_picture+=(84,105,113,96,102)[seq%5]
                    if seq in (27,56):next_picture+=210
                busy=bool(ready and ui.now-ready[-1]<busy_ms)
                pump(max(1,last_sleep[0]))
            begin_ms,end_ms=2000,9500
            rx=[t for t in ready if begin_ms<=t<end_ms]
            tx=[t for t in sent if begin_ms<=t<end_ms]
            gaps=[b-a for a,b in zip(rx,rx[1:])]
            gs=sorted(gaps)
            assert len(gs)>4
            print('WX modeled work ms',ec,dc,busy_ms,'7500ms tx/display submits',len(tx),len(rx),
                  'gap avg p95 max ms',round(mean(gs),1),gs[int(.95*(len(gs)-1))],max(gs),flush=True)
            assert len(tx)>=66 and len(rx)>=44 and max(gs)<550,(case,len(tx),len(rx),max(gs))
            assert all(b>a for a,b in zip(sent,sent[1:]))
            call('tirtc_video_stop',generation)
            pump(1)
            assert call('tirtc_video_is_stopped',generation) and not suspended
        return
    # A malformed first JPEG must not reserve a full display interval.
    generation,owner,incoming=161,2,True
    sent.clear();events.clear();drawn.clear()
    ui.now=300
    assert call('tirtc_video_start',2,generation,1,1)==0
    inject(320,240,'progressive')
    begin();assert not drawn and 'power' not in events
    inject(320,240);pump(15)
    assert len(drawn)==1 and 'power' not in events
    pump(125);assert events[:2]==['open','power']
    call('tirtc_video_stop',generation);pump(1)
    assert call('tirtc_video_is_stopped',generation)
    print('WX ARM rejected malformed first JPEG, drew the next at +15 ms before local sensor power',flush=True)
    for generation,owner,incoming in [(64,2,True),(65,2,False),(66,3,True),(166,3,False)]:
        drawn.clear()
        sent.clear()
        events.clear()
        assert call('tirtc_video_start',owner,generation,int(owner==2),int(incoming))==0
        inject(320,240)
        begin()
        assert drawn==[(320,240)] and suspended
        # Keep the monitor monotonic across real or delayed camera activation.
        for _ in range(39):
            if sent:break
            pump()
        assert sent and events[:2]==['open','power'],(events,sent)
        for x,y in ((256,192),(192,144),(192,256),(144,192),(240,320),(192,192),(480,640),(640,480),(320,240)):
            inject(x,y,'padding')
            pump()
        assert len(drawn)==10
        before=len(sent)
        queued=49152
        inject(320,240,'cut')
        pump()
        queued=0
        assert len(sent)==before and len(drawn)==10
        for mode in ('stale','wrong','progressive','big'):
            inject(mode=mode)
            pump()
        inject(640,640)
        pump()
        inject(320,239)
        pump()
        inject()
        pump(300)
        assert len(drawn)==10
        # A busy consumer sees only the freshest frame. Disabling the camera
        # must leave the remote renderer running and must stop local TX.
        busy=True
        inject(240,320)
        pump()
        inject(192,192)
        assert call('tirtc_video_set_enabled',generation,0)==0
        before=len(sent)
        busy=False
        pump()
        assert len(drawn)==11 and drawn[-1]==(192,192) and len(sent)==before
        assert call('tirtc_video_set_enabled',generation,1)==0
        pump()
        assert len(sent)==before+1
        call('tirtc_video_stop',generation-1)
        inject()
        pump()
        gen,tx,rx,drops=snapshot()
        assert (gen,tx,rx)==(generation,len(sent),12) and drops>=7,(gen,tx,rx,drops)
        call('tirtc_video_stop',generation)
        pump()
        assert call('tirtc_video_is_stopped',generation) and not suspended
        assert events==['open','power','off','power','off','close','clear'],events
        print('ARM video session',generation, '12 frames, shape, rejection, pressure, toggle and close OK',flush=True)
    # Remote viewing uses stream 11 only after the authorized subscriber
    # asks for video. It never renders a subscriber's picture on the panel.
    owner,incoming,generation=4,False,167
    sent.clear();drawn.clear();events.clear()
    assert call('tirtc_video_start',2,generation,0,1)!=0
    assert call('tirtc_video_start',3,generation,1,1)!=0
    assert call('tirtc_video_start_live',generation,0)==0
    begin()
    inject();pump()
    assert not sent and not drawn and events==['open']
    assert call('tirtc_video_set_enabled',generation,1)==0
    pump()
    assert len(sent)==1 and events==['open','power']
    count=len(encodes)
    queued=24576
    pump()
    assert len(encodes)==count and len(sent)==1
    queued=0
    pump()
    assert len(sent)==2 and not drawn
    assert call('tirtc_video_set_enabled',generation,0)==0
    pump();pump()
    assert len(sent)==2 and events[-1]=='off'
    assert call('tirtc_video_set_enabled',generation,1)==0
    pump()
    assert len(sent)==3
    call('tirtc_video_stop',generation)
    pump()
    assert call('tirtc_video_is_stopped',generation) and not suspended
    assert events==['open','power','off','power','off','close'],events
    print('ARM LIVE subscribed video, stream 11, 180 deg, no RX, pressure, mute, restart and close OK',flush=True)
    # Burst arrivals and a modem send queue are independent. Exercise both
    # without changing the receiver's clock to the transmitter's clock.
    if 'air_call_watch' not in sym:
        return
    owner,incoming,generation=2,True,67
    events.clear()
    sent.clear()
    drawn.clear()
    ui.now=0xfffffbe3
    assert call('tirtc_video_start',owner,generation,1,1)==0
    begin()
    for _ in range(25):
        if sent:break
        pump(84)
    assert sent
    before=len(sent)
    work_before=len(encodes)
    for queued in (49152,49153,65535,90112,131072):
        inject()
        pump(125)
        assert len(sent)==before,('unexpected send at backlog',queued)
    assert len(drawn)==5
    assert len(encodes)==work_before, "backpressure still ran the encoder"
    for queued in (19501,24576,0):
        pump(100)
    assert len(sent)==before+3,('slow recovery',sent)
    # The loading pattern crosses the 32-bit tick wrap. A stale frame
    # and an accidental burst must not survive the simulated stall.
    assert any(t>0xffff0000 for t in sent) and sent[-1]<0x10000,sent
    before=len(sent)
    rendered=len(drawn)
    inject()
    pump(550)
    assert len(sent)==before+1 and len(drawn)==rendered
    for _ in range(7):pump(10)
    assert len(sent)==before+1
    pump(15)
    assert len(sent)==before+2
    # Feed 15 Hz with deterministic bursts and handle backpressure from
    # a paused display while preserving upstream cadence.
    initial=len(sent)
    rendered=len(drawn)
    for i in range(300):
        busy=75<=i<95
        if i%20 in (0,5,14):inject()
        if i%50==0:
            inject(192,192)
            inject()
        pump(10)
    busy=False
    pushes,shows=len(sent)-initial,len(drawn)-rendered
    assert 35<=pushes<=37 and 21<=shows<=25,(pushes,shows)
    assert all(b-a>=70 for a,b in zip(sent[initial:],sent[initial+1:]))
    assert all(d==(320,240) for d in drawn[rendered:])
    gen,tx,rx,drops=snapshot()
    assert (gen,tx,rx)==(generation,len(sent),len(drawn)) and drops>=10
    call('tirtc_video_stop',generation)
    pump()
    assert call('tirtc_video_is_stopped',generation) and not suspended
    print('WX ARM burst traffic 3000 ms, TX',pushes,'display',shows,
          'queue boundary, tick wrap, stall recovery and pacing OK',flush=True)

    # Validate bounded smoothing on two genuinely different media timestamps.
    # A repeated timestamp must still be replaced, never shown twice.
    # Let the long duplex test resume the worker on the same virtual clock
    # as the audio capture, transmit and playout paths.
    from types import SimpleNamespace
    def start_video(epoch):
        nonlocal owner,incoming,generation,queued,busy
        owner,incoming,generation=2,True,epoch
        queued,busy=0,False
        events.clear()
        sent.clear()
        drawn.clear()
        assert call('tirtc_video_start',owner,generation,1,1)==0
        begin()
    def step_video(buffered,waiting):
        nonlocal queued,busy
        queued,busy=buffered,waiting
        assert suspended
        pump(0)
    def set_camera(enabled):
        assert call('tirtc_video_set_enabled',generation,int(enabled))==0
    def stop_video():
        call('tirtc_video_stop',generation)
        pump(0)
        assert call('tirtc_video_is_stopped',generation) and not suspended
        assert events[0]=='open' and events[-2:]==['close','clear']
        assert events.count('power')==events.count('off')
    # Keep the receiver ahead of the eight-Hz consumer and count the
    # actual decoder invocations as well as the display submissions.
    start_video(68)
    queued=19501
    for i in range(800):
        if i==200:
            mark=(len(encodes),len(sent),len(decodes),len(drawn))
        if i%10==0:inject()
        pump(5)
    counts=tuple(end-start for end,start in zip(
        (len(encodes),len(sent),len(decodes),len(drawn)),mark))
    assert counts==(36,36,24,24),counts
    assert all(80<=b-a<=85 for a,b in zip(sent[-36:],sent[-35:]))
    assert all(b-a==125 for a,b in zip(decodes[-24:],decodes[-23:]))
    stop_video()
    print('WX ARM 3000 ms encode/send/decode/display 36/36/24/24 OK',flush=True)
    start_video(69)
    initial=len(decodes)
    for pts in (0xffffffff-62,20):inject(pts=pts)
    pump(5);pump(125)
    assert len(decodes)==initial+2 and len(drawn)==2
    inject(pts=103);inject(pts=103)
    pump(125);pump(125)
    assert len(drawn)==3
    inject(pts=170);inject(pts=253)
    pump(100);pump(125)
    assert len(drawn)==4
    # Match the recorded out-of-order delivery pattern and a long empty
    # interval. The decoder must resume on the first fresh frame.
    pump(2283)
    inject()
    pump(5)
    assert len(drawn)==5
    stop_video()
    print('WX ARM 19501 queue floor, two-frame jitter, timestamp wrap, duplicates, expiry, 2283 ms gap OK',flush=True)
    # A QVGA JPEG is ~4.7 KiB on our measured scene. With zero drainage
    # do not submit 10 pictures in a second or keep encoding at 47 KiB.
    simulated_bytes=4700
    start_video(70)
    for _ in range(20):
        if sent:break
        pump(84)
    assert len(sent)==1
    queued=4700
    pump(90)
    assert len(sent)==2
    queued=9400
    work0=len(encodes)
    pump(90)
    assert len(sent)==2 and len(encodes)==work0
    for queued in (47645,47438,47778,47985):
        inject()
        pump(125)
    assert len(sent)==2 and len(encodes)==work0 and len(drawn)>=3
    queued=340
    pump(95)
    assert len(sent)==3
    stop_video()
    simulated_bytes=128
    print('WX ARM 47438 backlog no wasted encode, 8 Hz RX continues and TX drain resumes OK',flush=True)
    # Model a busy scene and a temporary reconfiguration failure. No
    # stale/double send, no camera restart, and the next call resets Q.
    for epoch,bad in ((71,False),(72,True)):
        fail_quality=bad
        qualities.clear()
        simulated_bytes=7040
        start_video(epoch)
        for i in range(1200):
            if contract>=(0,6,69):
                simulated_bytes=9410 if qualities[-1]==18 else (7440 if contract>=(0,6,73) else 7720)
            else:
                simulated_bytes=7040 if qualities[-1]==18 else (6040 if contract>=(0,6,67) else 4950)
            if i%20==0:inject()
            pump(5)
        assert 62<=len(sent)<=73 and len(drawn)>=46
        assert qualities[0]==18 and len(qualities)==2,qualities
        assert (qualities[-1]==18) if bad else (9<=qualities[-1]<18),qualities
        assert events.count('power')==1
        stop_video()
    fail_quality=False
    simulated_bytes=4960
    print('WX adaptive QVGA 5kB, bounded update, restore on failure, no camera restart OK',flush=True)
    if contract>=(0,6,67):
        # Match successive 5-6 kB writes in the real mobile call. Do not
        # consume a DMA frame during the short recheck. A draining queue
        # admits a fresh picture before the next 83 ms slot.
        for epoch,drain in ((73,True),(74,False)):
            qualities.clear()
            simulated_bytes=6080
            start_video(epoch)
            for _ in range(20):
                if sent:break
                pump(84)
            assert len(sent)==1
            queued=6080
            pump(90)
            assert len(sent)==2
            queued=12160
            before=len(encodes);n=len(drawn)
            inject()
            pump(90)
            assert len(encodes)==before and len(sent)==2
            pump(12)
            assert len(sent)==2
            if drain:queued=3100
            pump(12)
            assert len(sent)==(3 if drain else 2)
            pump(12)
            assert len(sent)==(3 if drain else 2) and len(drawn)>n
            if not drain:
                # Sustained growth still yields. There is no drain burst.
                assert len(encodes)==before
                queued=32000
                pump(95)
                assert len(sent)==2
                queued=0
                pump(96)
                assert len(sent)==3
            stop_video()
        simulated_bytes=6080
        print('WX bounded drain, hard pressure, RX progress and fresh-source recovery OK',flush=True)
    if contract>=(0,6,69):
        # Repeat a real radio pattern. Two full JPEGs accumulate then
        # clear during a recheck. The first affected window should slow
        # the clock one step without changing Q or emitting stale frames.
        qualities.clear()
        simulated_bytes=7440 if contract>=(0,6,73) else 7720
        start_video(75)
        for _ in range(20):
            if sent:break
            pump(84)
        assert len(sent)==1
        while len(sent)<12:
            n=len(sent)
            queued=7720*(n%3)
            inject()
            pump(125)
            if n%3==2:
                assert len(sent)==n and len(encodes)>0
                queued=0
                pump(12)
            assert len(sent)==n+1
        assert qualities==[18]
        queued=0
        a=len(sent);b=len(drawn)
        for i in range(2000):
            if i%20==0:inject()
            pump(5)
            if i==600:
                affected=len(sent)-a
                assert 32<=affected<=34,affected
            if i==1400:mark=len(sent)
        assert 35<=len(sent)-mark<=37 and len(drawn)-b>=78 and qualities==[18]
        stop_video()
        simulated_bytes=6080
        print('WX detail: transient backlog eases TX to 11, recovers 12, RX stays at 8 OK',flush=True)
    return SimpleNamespace(start=start_video,step=step_video,camera=set_camera,
            inject=inject,stop=stop_video,events=events,sent=sent,drawn=drawn,
            snapshot=snapshot)
