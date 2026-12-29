"""ARM application integration tests with synthetic input. No real hardware,
microphone, SIM, account, server or outgoing call. Use ui_replay.py --hm.
The fixture observes actions at the LVGL -> product boundary. The service
tests below separately exercise the linked C implementations.
"""
import hashlib
import json
import struct

BASE=0x0c600000


def expect(actual, expected):
    assert actual==expected, (actual,expected)


class Bench:
    def __init__(self,ui):
        self.ui=ui
        self.u=ui.u
        self.call=ui.m.call
        self.sym=ui.sym
        self.step=ui.step
        self.tap=ui.press
        self.handlers=[]
        self.actions=[]
        self.checks=[]
        self.base=BASE
        # Resolve file-scoped static functions by translation unit. There
        # are several unrelated s_phase, worker and accepted symbols.
        owner=None
        for obj in ui.elf.get_section_by_name('.symtab').iter_symbols():
            if obj['st_info']['type']=='STT_FILE':
                owner=obj.name.replace('\\','/').split('/')[-1]
            elif owner and obj.name and obj['st_info']['bind']=='STB_LOCAL':
                q=owner+':'+obj.name
                self.sym[q]=ui.m.syms[q]=int(obj['st_value'])
        action_entry=0x20031980
        self.u.mem_write(action_entry,b'\x70\x47')
        def intent(p,*_):
            code,page,index,value=struct.unpack('<BBBxI',self.u.mem_read(p,8))
            text=self.string(p+8,257)
            extra=self.string(p+265,128)
            self.actions.append((code,page,index,value,text,extra))
            return 0
        ui.hook(action_entry,intent)
        self.call('tirtc_ui_set_backend',action_entry|1,0)
    def ok(self,message):
        self.checks.append(message)
        print('ARM HM',message,flush=True)
    def hook(self,sym,fn):
        self.handlers.append(self.ui.hook(self.sym[sym],fn))
    def clear(self):
        while self.handlers:self.u.hook_del(self.handlers.pop())
    def string(self,addr,n):
        return bytes(self.u.mem_read(addr,n)).split(b'\0',1)[0].decode()
    def read(self,addr):
        return struct.unpack('<I',self.u.mem_read(addr,4))[0]
    def w(self,addr,n):
        self.u.mem_write(addr,struct.pack('<I',n&0xffffffff))
    def byte(self,name,value=None):
        a=self.sym[name]
        if value is not None:self.u.mem_write(a,bytes([value]))
        return self.u.mem_read(a,1)[0]
    def stack(self,index):
        from native_test import UC_ARM_REG_SP
        return self.read(self.u.reg_read(UC_ARM_REG_SP)+4*index)
    def heap(self):
        # Synthetic heap isolated from the app BSS, LVGL and emulated stack.
        top=0x0c640000
        allocations={}
        def alloc(n,*_):
            nonlocal top
            if not n:return 0
            p=top
            top+=(n+15)&~15
            assert top<0x0c7f0000
            allocations[p]=n
            self.u.mem_write(p,bytes(n))
            return p
        def drop(p,*_):
            if p:assert allocations.pop(p,None) is not None
        def resize(p,n,*_):
            dest=alloc(n)
            if p and dest:self.u.mem_write(dest,bytes(self.u.mem_read(p,min(n,allocations[p]))))
            drop(p)
            return dest
        for k,f in {'malloc':alloc,'free':drop,'calloc':lambda a,b,*_:alloc(a*b),'realloc':resize}.items():
            self.hook(k,f)
        return allocations
    def page(self,n):
        self.step(2)
        actual=self.u.mem_read(self.sym['ui_page'],1)[0]
        assert actual==n,(n,actual,[a[0:4] for a in self.actions[-4:]])
    def show(self,n):
        self.ui.goto(n)
        self.page(n)
    def publish(self,k,s):
        self.u.mem_write(BASE,bytes(s)+bytes(24576))
        expect(self.call('tirtc_ui_publish_'+k,BASE),0)
    def event(self,code,value=None):
        a=self.actions[-1]
        assert a[0]==code and (value is None or a[3]==value),(a[:4],code,value)
        return a
    def hold(self,x,y):
        self.ui.touch=(x,y)
        self.step(2)
    def release(self):
        self.ui.touch=None
        self.step(3)
    def delay(self,n):
        self.ui.now=(self.ui.now+n)&0xffffffff
        self.step(2)
    def photo(self,name):
        toast=self.read(self.sym['tirtc_ui.c:toast'])
        if toast and not self.call('lv_obj_has_flag',toast,1):
            # Some valid actions (e.g. a dial request) produce a 2.4s
            # notification. Wait for normal expiry before the next picture.
            page=self.byte('ui_page')
            self.delay(2500)
            self.page(page)
            assert self.call('lv_obj_has_flag',toast,1),('persistent toast',name)
        self.ui.frame('hm-'+name)


def controls(b):
    def remote(state,gen,revision,mic=1,speaker=1,camera=1):
        b.publish('remote',struct.pack('<B3xIII6B2xi',state,gen,8,revision,
              mic,speaker,camera,1,1,1,0))
        b.step(2)
    for page in (0,1):
        b.show(page)
        remote(2,121,1)
        if not page:b.photo('live')
        b.tap(156,120);b.page(15)
        if not page:b.photo('controls')
        b.tap(70,160)
        assert b.event(29,0)[5]=='121'
        remote(2,121,2,0)
        b.tap(220,160)
        assert b.event(30,0)[5]=='121'
        remote(2,121,3,0,0)
        b.tap(70,207)
        assert b.event(31,0)[5]=='121'
        # A newer session under a held finger must not get the old hangup.
        remote(2,121,4,0,0,0)
        count=len(b.actions)
        b.hold(235,207);remote(2,122,5)
        b.release()
        assert len(b.actions)==count
        b.tap(235,207)
        assert b.event(28,0)[5]=='122'
        remote(4,122,6)
        b.tap(18,17);b.page(0)
        remote(0,0,7)
    remote(2,123,8)
    count=len(b.actions)
    b.hold(146,122);remote(4,123,9);b.release()
    assert len(b.actions)==count
    remote(2,124,10)
    b.tap(298,170)
    assert b.event(28,0)[5]=='124'
    remote(0,0,11)
    b.ok('LIVE home/clock controls, mic + speaker + camera + end, stale press and one-tap exit')


def recorder(b):
    opened=[]
    state=[2]
    choices=[]
    def view(ptr,*_):
        b.u.mem_write(ptr,struct.pack('<B3x4I',state[0],3,3,0,3000)+bytes(68))
    b.hook('rec_view',view)
    b.hook('rec_open',lambda *_:opened.append(b.ui.now))
    b.hook('rec_choose',lambda a,*_:choices.append(a))
    b.hook('rec_page_lost',lambda *_:1)
    b.show(2)
    b.tap(222,65);b.page(2)
    assert not opened
    b.delay(2460)
    b.hold(229,65)
    b.ui.touch='missing'
    b.delay(320)
    b.ui.touch=(229,65)
    b.delay(1700)
    b.release();b.page(2)
    assert not opened
    b.hold(231,65);b.delay(1500)
    b.ui.touch='error';b.delay(280);b.release();b.page(2)
    assert not opened
    b.hold(231,65);b.delay(1500)
    assert not opened
    b.release();b.page(16)
    assert len(opened)==1 and not choices
    b.photo('recording')
    b.tap(48,174);expect(choices,[5])
    state[0]=10;b.delay(240);b.photo('pause')
    b.tap(154,174);expect(choices,[5,6])
    state[0]=2;b.delay(240)
    b.tap(255,174);expect(choices,[5,6,7])
    state[0]=0;b.delay(220);b.page(0)
    b.ok('recorder: short tap and touch loss ignored, deliberate 1.5 s hold, pause, resume, upload intent')


def group(b):
    def room(gen=0,connected=True):
        data=bytearray(512)
        struct.pack_into('<6B8s128s2xIB',data,0,1,int(gen>0),int(gen>0 and connected),0,0,0,
                         b'123456' if gen else b'',b'',gen,2 if gen else 0)
        if gen:
            struct.pack_into('<64s64s2B64s64s2B',data,149,b'A',b'Air780EHV',1,0,b'B',b'HM Pro',0,1)
        b.publish('room',data)
        b.step(3)
    def digit(n):
        i=9 if n==0 else n-1
        b.tap(45+(i%4)*76,110+(i//4)*50)
    b.show(2)
    room()
    b.tap(108,106);b.page(13)
    b.tap(128,115);b.page(14)
    b.photo('create')
    b.tap(270,210);b.event(23)
    b.delay(1280);b.tap(21,18);b.page(13)
    b.tap(105,168);b.page(14)
    b.photo('join')
    count=len(b.actions)
    digit(1);b.tap(270,210)
    assert len(b.actions)==count
    b.delay(2600)
    for n in (2,3,4,5,6):digit(n)
    b.tap(210,59)
    for n in (7,8,9,0):digit(n)
    b.tap(270,210)
    expect(b.event(24)[4:],('123456','7890'))
    room(814)
    b.page(13);b.photo('ptt')
    b.hold(160,219)
    expect(b.event(26,1)[4:],('123456','814'))
    b.release();b.event(26,0)
    for fault in ('missing','error'):
        b.hold(160,219);b.event(26,1)
        b.ui.touch=fault;b.delay(320);b.event(26,0)
        m=len(b.actions)
        b.ui.touch=(160,219);b.delay(950)
        assert len(b.actions)==m
        b.release()
    b.hold(160,219);b.event(26,1)
    room(815)
    assert b.event(26,0)[5]=='814'
    b.release()
    b.tap(266,20);b.tap(244,198)
    assert b.event(25)[5]=='815'
    room()
    b.show(0)
    b.ok('ROOM create, short code rejected, 6+4 join, PTT release, lost touch x2, supersession and confirmed exit')


def contacts(b):
    def publish(offline=False):
        data=struct.pack('<4B96s64sBB96s64sBB',1,0,0,2,b'w000',b'WeChat',0,1,b'd000',b'HM Pro',not offline,0)
        b.publish('contacts',data)
        b.step(2)
    b.show(2)
    publish()
    b.tap(66,68);b.page(3);b.photo('contacts')
    b.tap(235,20);b.event(7)
    for row,wx,owner in [(0,1,'w000'),(1,0,'d000')]:
        b.tap(60,73+row*66);b.page(4)
        if not row:b.photo('wx-detail')
        else:b.photo('dev-detail')
        for x,action in [(75,8),(233,9)]:
            b.tap(x,210)
            assert b.event(action,wx)[4]==owner
        b.tap(19,18);b.page(3)
    publish(True);b.tap(70,139);b.page(4)
    m=len(b.actions)
    b.tap(75,210);b.tap(233,210)
    assert len(b.actions)==m
    b.show(0);b.delay(2600)
    b.ok('CONTACTS refresh, WeChat and device voice/video intents, offline peer blocked')


def network(b):
    samples=[]
    restarts=[]
    ob={'ip':b'10.0.0.9','sim':0,'reg':1,'owner':0}
    def modem(addr,*_):
        if ob.get('error'):return -1
        address=ob['ip']
        b.u.mem_write(addr,struct.pack('<8i40s48s64s',ob['sim'],ob['reg'],int(bool(address)),25,-97,-8,10,-84,address,b'',b'test'))
        return 0
    def publish(ptr,*_):
        samples.append(tuple(b.u.mem_read(ptr,5)))
        return 0
    b.hook('tirtc_ui_publish_network',publish)
    b.hook('xt_cell_get',modem)
    b.hook('xt_cell_reconnect',lambda *_:restarts.append(b.ui.now))
    b.hook('liot_rtc_get_time',lambda *_:0)
    b.hook('demo_tirtc_get_connection_snapshot',lambda ptr,*_:b.u.mem_write(ptr,bytes([ob['owner']])+bytes(23)))
    b.hook('liot_rtos_task_create',lambda ptr,*_: b.w(ptr,1))
    def route():
        b.call('tirtc_network_get_snapshot',BASE)
        return struct.unpack('<B3xiIB',b.u.mem_read(BASE,13))
    def poll():
        b.call('air_network_poll',1)
        return route()
    def later(ms):
        b.ui.now=(b.ui.now+ms)&0xffffffff
        b.call('tirtc_network_publish')
        return route()
    def manual():
        b.u.mem_write(BASE,b'\4'+bytes(400))
        return b.call('tirtc_network_action',BASE,0)
    clock=b.ui.now
    assert manual()!=0
    assert b.call('tirtc_network_start')==0
    b.ui.now=0xfffff200
    start=poll()
    assert start[0] and start[2] and start[3],start
    g=start[2]
    expect(samples[-1],(1,1,0,0,1))
    for _ in range(8):
        b.call('tirtc_network_publish')
    assert len(samples)==1
    ob['error']=True
    assert later(6000)==start and samples[-1]==(1,1,0,0,0)
    assert later(8400)==start
    b.call('tirtc_network_note_call_rx',g,0)
    assert later(900)==start and samples[-1]==(0,0,0,0,0)
    ob['error']=False
    assert poll()==start  # a stale UI must not churn the active route
    later(14300)
    b.call('tirtc_network_note_call_rx',g,1)
    b.call('tirtc_network_note_call_rx',g-1,0)
    expired=later(701)
    assert not expired[0] and expired[2]!=g
    b.call('tirtc_network_note_call_rx',g,0)
    assert not route()[0]
    g=poll()[2]
    for i in range(1,30):
        assert later(1000)[0]
        b.call('tirtc_network_note_call_rx',g,0)
    assert not later(1000)[0]
    g=poll()[2]
    ob['ip']=b'10.0.0.10'
    assert poll()[2]!=g
    assert manual()==0 and poll()[0] and not restarts
    ob.update(ip=b'',sim=1)
    manual();assert not poll()[0] and not restarts
    ob.update(sim=0,owner=3)
    manual();poll();assert not restarts
    ob.update(owner=0)
    manual();manual();poll();manual();poll()
    assert len(restarts)==1
    later(5000);manual();poll()
    assert len(restarts)==2
    ob.update(ip=b'10.0.0.9')
    assert poll()[0]
    b.call('air_route_retrying')
    assert samples[-1][2] and not route()[0],samples[-1]
    later(15001)
    assert samples[-1]==(0,0,0,0,0)
    b.ui.now=clock
    b.w(b.sym['network_task'],0)
    b.ok('LTE signal 6 s, route 15 s, active RX evidence capped 30 s, wrap, wrong SIM/epoch, reattach guard')


def settings(b):
    # Real menu and expression callbacks. A sleeping screen consumes the
    # wake-up tap; the next tap may issue an action.
    b.show(2)
    b.tap(230,171);b.page(5)
    b.tap(149,73);b.page(6);b.photo('preview')
    b.tap(138,212);b.page(0)
    assert any(a[0]==19 and a[2]==1 for a in b.actions)
    b.delay(300200)
    assert b.u.mem_read(b.sym['lit'],1)[0]==0
    n=len(b.actions)
    b.tap(155,121);b.step(3)
    assert b.u.mem_read(b.sym['lit'],1)[0]==1 and len(b.actions)==n
    # The settings backend stages RAM, then writes only after media is idle.
    data={}
    external={'busy':False,'short':False}
    def load(name,p,unit,n):
        key=b.string(name,50)
        assert key=='air_display_v1.dat' and unit==1 and n==9
        if key not in data:return -1
        raw=data[key][:n]
        b.u.mem_write(p,raw)
        return len(raw)
    def save(name,p,unit,n):
        key=b.string(name,50)
        assert key=='air_display_v1.dat' and unit==1 and n==8
        if external['short']:return 4
        data[key]=bytes(b.u.mem_read(p,n))
        return n
    def change(kind,index=0,val=0):
        b.u.mem_write(BASE,struct.pack('<BBBxI',kind,7,index,val)+bytes(385))
        return b.call('app_ui_action',BASE,0)
    def poll(offset):
        b.call('air_screen_poll',(b.ui.now+offset)&0xffffffff)
    b.hook('liot_nvm_fread',load);b.hook('liot_nvm_fwrite',save)
    b.hook('tirtc_calls_has_session',lambda *_:int(external['busy']))
    b.call('air_screen_load')
    assert change(17,val=7)!=0 and change(19,23)!=0 and change(18)!=0
    assert change(19,1)==0 and change(17,val=10)==0
    poll(1199)
    assert not data
    external['busy']=True
    poll(1200)
    assert not data
    external['busy']=False
    poll(1220)
    saved=data['air_display_v1.dat']
    expect(saved,b'XTD\1\1\12\xfe\xf5')
    b.call('air_screen_load')
    assert not change(19,1)
    assert not change(17,val=1)
    external['short']=True
    poll(1300)
    assert data['air_display_v1.dat']==saved
    external['short']=False
    poll(16299);assert data['air_display_v1.dat']==saved
    poll(16300);assert data['air_display_v1.dat'][4:6]==bytes([1,1])
    for bad in (saved[:-1],saved+b'?',saved[:6]+bytes(2)):
        data['air_display_v1.dat']=bad
        b.call('air_screen_load')
        assert not change(17,val=5) and not change(19,0)
        poll(1550)
        assert data['air_display_v1.dat']==bad
    # Pump the queued short-write warning, then let LVGL retire it. Service
    # tests use synthetic timestamps, not a real 15-second wall-clock wait.
    b.step(3)
    toast=b.read(b.sym['tirtc_ui.c:toast'])
    assert toast and not b.call('lv_obj_has_flag',toast,1)
    assert '设置保存失败' in b.string(b.call('lv_label_get_text',toast),96)
    b.delay(2500)
    assert b.call('lv_obj_has_flag',toast,1)
    b.ok('UI face preview/apply, 5 min sleep/wake, debounce, busy deferral, I/O retry, notice expiry and corrupt record')


def arbitration(b):
    b.hook('runtime_route_matches',lambda *_:1)
    b.byte('tirtc_runtime.c:s_ready',1)
    last=0
    for repetition in range(20):
        for owner in (1,2,3,4,5):
            assert b.call('demo_tirtc_session_claim',owner,BASE)==0
            generation=b.read(BASE)
            assert generation and generation!=last
            assert not b.call('demo_tirtc_recorder_reserve')
            assert not b.call('demo_tirtc_admission_try_enter')
            assert b.call('demo_tirtc_session_claim',owner%5+1,BASE+8)!=0
            assert b.call('demo_tirtc_session_release',owner,generation+1)!=0
            assert b.call('demo_tirtc_session_release',owner,generation)==0
            last=generation
        assert b.call('demo_tirtc_recorder_reserve')
        assert not b.call('demo_tirtc_recorder_reserve')
        assert b.call('demo_tirtc_session_claim',1,BASE)!=0
        assert not b.call('demo_tirtc_admission_try_enter')
        b.call('demo_tirtc_recorder_release')
        assert b.call('demo_tirtc_admission_try_enter')
        assert not b.call('demo_tirtc_recorder_reserve')
        b.call('demo_tirtc_admission_leave')
    b.byte('tirtc_runtime.c:s_ready',0)
    assert b.call('demo_tirtc_session_claim',1,BASE)!=0
    b.ok('RTC 20 cycles x AI/WX/DEV/WEB/ROOM and recorder mutual exclusion, stale release and re-entry')


def opus(b):
    import math
    active=b.heap()
    ctx=BASE+0x9000
    mic=ctx+64
    packet=mic+1024
    pcm=packet+2048
    for video in (0,1,0):
        b.u.mem_write(ctx,bytes(8))
        expect(b.call('calls_dev_opus_init',ctx),0)
        if video:expect(b.call('calls_dev_opus_set_video_complexity',ctx),0)
        for i in range(6):
            signal=[int(4100*math.sin((i*320+k)*2*math.pi*360/16000)) for k in range(320)]
            b.u.mem_write(mic,struct.pack('<320h',*signal))
            size=b.call('calls_dev_opus_encode_20ms',ctx,mic,packet,1275)
            assert 1<=size<=1275,size
            expect(b.call('calls_dev_opus_packet_samples',packet,size),320)
            expect(b.call('calls_dev_opus_decode',ctx,packet,size,pcm,1920),320)
            if i:
                assert max(map(abs,struct.unpack('<320h',b.u.mem_read(pcm,640))))>120
        b.call('calls_dev_opus_reset',ctx)
        b.call('calls_dev_opus_deinit',ctx)
        assert not active
    b.ok('DEV production Opus 16 kHz 20 ms encode/decode, audio/video/audio re-entry and heap cleanup')


def ai_contacts(b):
    # Real command parser, resolver, HTTP-response validation, correlation
    # and call-worker enqueue. No network, token or dialled peer.
    active=b.heap()
    actions=[]
    finished=[]
    requests=[]
    ack=[True]
    ai='tirtc_ai.c:'
    book='tirtc_contacts.c:'
    call='tirtc_calls.c:'
    b.byte(book+'s_started',1)
    b.byte('tirtc_runtime.c:s_ready',1)
    b.hook('runtime_route_matches',lambda *_:1)
    b.hook(ai+'route_current',lambda *_:1)
    b.hook(ai+'finish',lambda code,*_:finished.append(code))
    b.hook('tirtc_ui_publish_ai',lambda *_:0)
    b.hook('tirtc_ui_publish_contacts',lambda *_:0)
    b.hook('tirtc_group_suspend',lambda *_:0)
    b.w(b.sym[call+'s_task'],1)
    b.w(b.sym[call+'s_http_task'],2)
    expect(b.call('demo_tirtc_session_claim',1,BASE+1500),0)
    gen=b.read(BASE+1500)
    b.w(b.sym[ai+'s_generation'],gen)
    b.byte(ai+'s_phase',4)
    b.byte(ai+'s_want',1)
    b.w(b.sym[ai+'s_request'],12);b.w(b.sym[ai+'s_running'],12)
    def identity(p,*_):
        b.u.mem_write(p,struct.pack('<4I',7,9,8,0))
        return 1
    def bound(p,*_):
        raw=bytearray(96)
        raw[0]=6
        struct.pack_into('<I',raw,28,9)
        b.u.mem_write(p,bytes(raw))
    def book_http(service,method,path,body):
        assert b.string(path,50)=='/v1/call/device/contacts' and not body
        p,size,status=b.stack(0),b.stack(1),b.stack(2)
        contacts=[dict(device_id='dev-A',type='device',online=True,name='Peer'),
                  dict(device_id='wx-A',type='voip',wx_app_id='fixture',wx_model_id='test',name='Peer'),
                  dict(device_id='dev-B',type='device',online=False,name='Away')]
        raw=json.dumps(dict(code=0,data=dict(contacts=contacts)),separators=(',',':')).encode()+b'\0'
        assert len(raw)<size
        b.u.mem_write(p,raw);b.w(status,200);requests.append(service)
        return 0
    def send(owner,g,word,p):
        expect((owner,g,word),(1,gen,0x2100))
        n=b.stack(0)
        obj=json.loads(bytes(b.u.mem_read(p,n)).decode())
        actions.append(obj)
        return n+4 if ack[0] else n
    b.hook('demo_binding_service_context',identity)
    b.hook('demo_binding_service_context_current',lambda *_:1)
    b.hook('demo_binding_get_snapshot',bound)
    b.hook('demo_binding_service_request_guarded',book_http)
    b.hook('demo_tirtc_send_command',send)
    def command(identifier,target,scope,media):
        args={'target':target}
        if scope:args['contact_type']=scope
        if media:args['call_type']=media
        obj=dict(id=identifier,jsonrpc='2.0',method='device_action',
                 params={'action':'call_contact','arguments':args})
        data=json.dumps(obj,separators=(',',':')).encode()
        b.u.mem_write(BASE,data+b'\0')
        node=b.call('cJSON_Parse',BASE)
        assert node
        b.call(ai+'call_received',node)
        b.call('cJSON_Delete',node)
    # A numeric RPC id may exceed 32 bits and must retain its JSON type.
    for value in (0,-1,0.5,9007199254740991,-9007199254740991,9007199254740992):
        low,high=struct.unpack('<II',struct.pack('<d',float(value)))
        for size in (2,32):
            valid=value==int(value) and abs(value)<2**53 and len(str(value))<size
            want=str(value) if valid else ''
            expect(b.call('air_json_id',BASE,size,low,high),len(want))
            expect(b.string(BASE,size),want)
    for i,(target,scope,media,outcome) in enumerate((
        ('Peer',None,None,'ambiguous'), ('Pee',None,None,'not_found'),
        ('Away','device','audio','offline'), ('Peer','device','voice','accepted'),
        ('Peer','wechat','video','accepted'), ('wx-A',None,'audio','accepted'),
        ('dev-A',None,None,'accepted'), ('dev-A',None,'video','short_ack'),
        ('Peer','device','audio','contacts_timeout'))):
        identifier=('id0',2,0,-1234,9007199254740991,-9007199254740991,'0006',8,'id8')[i]
        ack[0]=outcome!='short_ack'
        mark=len(finished);req=len(requests);acks=len(actions)
        command(identifier,target,scope,media)
        command(identifier,target,scope,media)
        assert len(actions)==acks
        b.ui.now+=12010 if outcome=='contacts_timeout' else 1010
        if outcome!='contacts_timeout':b.call(book+'contacts_step')
        b.call(ai+'call_lookup_step')
        expect(len(actions),acks+1)
        assert len(requests)==req+int(outcome!='contacts_timeout')
        response=actions[-1]
        expect(response['id'],identifier)
        if outcome in ('accepted','short_ack'):
            result=response['result']
            wx=target=='wx-A' or scope=='wechat'
            video=media in (None,'video')
            expect((result['status'],result['contact_type'],result['call_type']),
                   ('accepted','wechat' if wx else 'device','video' if video else 'audio'))
        else:expect(response['error']['data']['status'],outcome)
        if outcome=='accepted':
            expect(b.byte(call+'s_pending_dial'),1)
            expect(b.byte(call+'s_pending_video'),int(video))
            expect(b.string(b.sym[call+'s_pending_contact'],96),'wx-A' if wx else 'dev-A')
            assert len(finished)==mark+1
            b.byte(call+'s_pending_dial',0)
        else:
            assert not b.byte(call+'s_pending_dial') and len(finished)==mark
        assert not active
    b.byte(ai+'s_phase',0);b.byte(ai+'s_want',0)
    for key in ('s_request','s_running','s_generation'):b.w(b.sym[ai+key],0)
    expect(b.call('demo_tirtc_session_release',1,gen),0)
    b.byte('tirtc_runtime.c:s_ready',0)
    b.byte(book+'s_started',0)
    b.w(b.sym[call+'s_task'],0);b.w(b.sym[call+'s_http_task'],0)
    b.ok('AI call_contact through fresh directory to device/WX voice/video queue, dedupe, ambiguity, timeout, offline and short ACK')


def remote_backend(b):
    # Real incoming admission, control and cleanup. Stub only identity/time,
    # service transport and the media devices, which have separate replays.
    svc='tirtc_remote.c:'
    rtc='tirtc_runtime.c:'
    incoming=0x2005a001
    controls=[];camera=[];talk=[];rx=[];ended=[];opened=[];messages=[]
    ctx={'bound':True,'page':0,'idle':True,'video_ready':False}
    b.byte(rtc+'s_ready',1)
    b.byte(svc+'s_available',1)
    b.byte(svc+'s_page',0)
    def bound(ptr,*_):
        b.u.mem_write(ptr,struct.pack('<4I',7,9,8,0))
        return int(ctx['bound'])
    def rendered(ptr,*_):
        b.u.mem_write(ptr,bytes([ctx['page']]))
        return 1
    def send(owner,g,word,p):
        expect((owner,g),(4,gen))
        messages.append(word&65535)
        return b.stack(0)+4
    def set_controls(owner,g,spk,mic):
        expect((owner,g),(4,gen))
        controls.append((spk,mic,b.stack(0)))
    def receive(owner,g,info,data):
        expect((owner,g),(4,gen))
        rx.append(tuple(b.u.mem_read(info,3)))
    def task(*_):
        b.u.reg_write(b.ui.UC_ARM_REG_LR,0x200f0001)
    for symbol,hook in {
        'liot_rtos_task_sleep_ms':task,
        'runtime_route_matches':lambda *_:1,
        'demo_binding_service_context':bound,
        'demo_binding_service_context_current':lambda *_:int(ctx['bound']),
        'tirtc_ui_get_rendered_page':rendered,
        'tirtc_preferences_get':lambda p,*_:b.u.mem_write(p,bytes([8,8,1,1])),
        'tirtc_ui_publish_remote':lambda *_:0,
        'tirtc_status_event':lambda *_:0,
        'calls_audio_start':lambda o,g,*_:opened.append((o,g)),
        'calls_audio_set_session_controls':set_controls,
        'calls_audio_step':lambda *_:0,
        'calls_audio_receive':receive,
        'calls_audio_stop':lambda *_:0,
        'demo_tirtc_subscribe_audio':lambda o,g,s,*_:talk.append((o,g,s)),
        'demo_tirtc_send_command':send,
        'demo_tirtc_disconnect':lambda o,g,*_:ended.append((o,g)),
        'tirtc_video_start_live':lambda g,v,*_:opened.append(('live',g,v)),
        'tirtc_video_set_enabled':lambda g,v,*_:camera.append((g,v)),
        'tirtc_video_get_snapshot':lambda p,*_:b.w(p,0),
        'tirtc_video_stop':lambda *_:0,
        'tirtc_video_is_stopped':lambda *_:int(ctx['video_ready'])
    }.items():b.hook(symbol,hook)
    def action(code,value=0,serial=0):
        b.u.mem_write(BASE,struct.pack('<BBBxI257s128s',code,ctx['page'],0,value,
                                      b'',str(serial).encode()))
        return b.call('tirtc_remote_action',BASE)
    def step():
        b.ui.now+=10
        b.call(svc+'worker',0)
    def accept():
        return b.call(svc+'accepted',incoming)
    ctx['bound']=False
    assert accept()
    ctx['bound']=True
    assert b.call('demo_tirtc_recorder_reserve')
    assert accept()
    b.call('demo_tirtc_recorder_release')
    for page in (2,15):
        ctx['page']=page
        assert accept()
        expect(action(1,page),0)
        ctx['page']=0
        assert accept()
        expect(action(1,0),0)
    for session,home in enumerate((0,1)):
        ctx['page']=home
        expect(action(1,home),0)
        expect(accept(),0)
        assert accept()
        gen=b.read(b.sym[svc+'s_generation'])
        assert gen
        step();step()
        expect(b.byte(svc+'s_phase'),2)
        expect(opened[-1],(4,gen))
        expect(talk[-2:],[(4,gen,10),(4,gen,14)])
        assert not controls[-1][-1] and messages[-1]==0x1106
        assert b.call(svc+'subscribe_video',incoming,1)
        assert b.call(svc+'subscribe_audio',incoming+1,10)
        expect(b.call(svc+'subscribe_audio',incoming,10),0)
        expect(b.call(svc+'subscribe_video',incoming,11),0)
        step()
        expect(opened[-1],('live',gen,0))
        expect(controls[-1],(1,1,1));expect(camera[-1],(gen,1))
        expect(action(1,15),0);step()
        assert not b.byte(svc+'s_stop') and b.call('tirtc_remote_has_session')
        assert action(28,0,gen+1) and action(31,2,gen)
        for code in (29,30,31):expect(action(code,0,gen),0)
        expect(controls[-1],(0,0,1));expect(camera[-1],(gen,0))
        for code in (29,30,31):expect(action(code,1,gen),0)
        expect(controls[-1],(1,1,1));expect(camera[-1],(gen,1))
        rx.clear()
        for stream,media,rate in ((10,2,0),(14,2,1),(1,2,0),(10,1,0),(14,2,3)):
            b.u.mem_write(BASE,struct.pack('<4B2I',stream,media,rate,0,20,160)+bytes(160))
            b.call(svc+'audio_received',incoming,BASE,BASE+12)
        expect(rx,[(10,2,0),(14,2,1)])
        b.call(svc+'unsubscribe_video',incoming,11)
        b.call(svc+'unsubscribe_audio',incoming,10)
        expect(camera[-1],(gen,0))
        assert not controls[-1][-1]
        if session==0:
            expect(action(28,0,gen),0)
            assert action(29,1,gen)
        else:
            b.ui.now+=30010
        step();step()
        assert b.call('tirtc_remote_has_session')
        expect(ended[-1],(4,gen));expect(messages[-1],0x1104)
        b.call(rtc+'runtime_active_clear_locked')
        step()
        assert b.call('tirtc_remote_has_session')
        ctx['video_ready']=True
        step()
        assert not b.call('tirtc_remote_has_session')
        ctx['video_ready']=False
    expect(len(ended),2)
    b.byte(svc+'s_available',0)
    b.byte(svc+'s_page',0)
    b.byte(rtc+'s_ready',0)
    b.ok('LIVE admission, A-law 10/14 RX, video 11, generation, active controls, end + idle expiry and late camera stop')


def room_backend(b):
    group='tirtc_group.c:'
    def addr(name):return b.sym[group+'s_'+name]
    def setflag(name,v=1):b.byte(group+'s_'+name,v)
    def mic():return b.byte(group+'s_mic_gate')
    def granted(ptr,*_):
        b.u.mem_write(ptr,struct.pack('<4I',1,2,3,0))
        return int(permission[0])
    def action(code,value=0,room=b'123456',extra=b'843'):
        b.u.mem_write(BASE,struct.pack('<BBBxI257s128s',code,13,0,value,room,extra))
        return b.call('tirtc_group_action',BASE)
    def change(user=0):
        b.u.mem_write(addr('assignment'),struct.pack('<65s7sIBBxx',b'room' if user else b'',
                       b'123456' if user else b'',4,user,0))
        b.w(addr('ui_generation'),843)
    permission=[False]
    b.hook('demo_binding_service_context',granted)
    setflag('initialized')
    expect(action(21,1),0)
    setflag('foreground')
    change()
    assert action(24,extra=b'1234')
    permission[0]=True
    for invalid in (b'12345',b'12345z',b'1234567'):
        assert action(24,room=invalid,extra=b'1234')
    for invalid in (b'123',b'000x',b'12345'):
        assert action(23,extra=invalid) and action(24,extra=invalid)
    for cmd,code,pw in ((23,b'',b''),(23,b'',b'1234'),(24,b'123456',b'0456')):
        expect(action(cmd,room=code,extra=pw),0)
        assert action(cmd,room=code,extra=pw)
        expect(b.string(addr('control_code'),7),code.decode())
        expect(b.string(addr('control_password'),5),pw.decode())
        setflag('control_pending',0)
    change(1)
    b.call('tirtc_group_set_audio_config',8,8,1,1)
    assert action(26,1)
    setflag('joined');setflag('accept_audio')
    assert action(26,1,extra=b'842') and action(26,1,room=b'123451')
    assert not mic()
    expect(action(26,1),0)
    assert mic()
    expect(b.read(addr('ptt_until')),(b.ui.now+750)&0xffffffff)
    assert action(26,0,extra=b'842') and mic()
    expect(action(26,0),0)
    assert not mic()
    expect(action(26,1),0)
    b.call('tirtc_group_set_audio_config',8,8,1,0)
    assert not mic() and action(26,1)
    b.call('tirtc_group_set_audio_config',8,8,1,1)
    expect(action(26,1),0)
    assert action(25,extra=b'842') and mic()
    expect(action(25),0)
    assert not mic() and action(26,1)
    setflag('control_pending',0)
    expect(action(26,1),0)
    b.call('tirtc_group_suspend')
    assert not mic() and action(26,1)
    expect(action(2),0)
    change()
    for key in ('initialized','joined','mic_dirty','suspend_requested','capture_discard'):
        setflag(key,0)
    b.ok('ROOM authorization, guarded create/join/leave, stale generation, PTT renew/release, mute and suspend')


def peer_audio(b):
    from peer_audio import Loop
    Loop(b).test()
    b.ok('LIVE A-law 8/16 kHz, DEV Opus + A-law voice/video, loopback + mute + PCM retry + teardown x5')


def side_keys(b):
    b.show(0)
    # Former +/- and mic locations are canvas now. Start in free space
    # or slide off a real button. A lost sample cannot rearm a gesture.
    def silent():
        expect(b.call('tirtc_keys_poll',b.ui.now),0)
        assert not b.call('tirtc_keys_poll_ai_press',b.ui.now)
        assert not b.call('tirtc_keys_ai_held',b.ui.now)
    for start in ((319,120),(0,70),(0,167)):
        for destination in ((180,121),'missing','error'):
            count=len(b.actions)
            b.hold(*start);silent()
            b.ui.touch=destination;b.delay(320);silent()
            b.ui.touch=start;b.delay(1700);silent()
            b.release();silent()
            b.page(0)
            assert count==len(b.actions)
    # The rightmost pixels open the menu, proving the old gutter is gone.
    b.tap(318,18);b.page(2)
    b.tap(12,16);b.page(0)
    b.ok('Full-panel edge touch: menu, drag, missing sample, bus error and no phantom hardware keys')


def calls_flow(b):
    from calls_flow import run
    run(b)


def call_keys(b):
    def snapshot(session,state,video,incoming=True,camera=None):
        raw=bytearray(512)
        struct.pack_into('<BB2xIII3B',raw,0,state,video,session,0,b.ui.now,incoming,1,video if camera is None else camera)
        raw[24:28]=b'test';raw[120:124]=b'Peer'
        b.publish('call',raw)
        b.step(3)
    b.show(0)
    snapshot(11,2,1)
    b.page(10)
    def stale(x,y,code,session,state):
        count=len(b.actions)
        b.hold(x,y);snapshot(session,state,1);b.release()
        assert not any(c[0]==code for c in b.actions[count:]),('stale call key',code)
    stale(231,209,10,17,2)
    stale(67,209,11,12,2)
    b.tap(231,209);b.event(10,12)
    snapshot(12,4,1)
    b.page(10)
    stale(286,120,16,18,4)
    stale(286,40,15,19,4)
    stale(286,200,12,12,4)
    b.tap(286,120);expect(b.event(16,0)[5],'12')
    # The service publishes the applied value, otherwise an old camera=on
    # snapshot overrides the optimistic button on the next GUI iteration.
    snapshot(12,4,1,camera=0)
    b.tap(286,120);expect(b.event(16,1)[5],'12')
    snapshot(12,4,1,camera=1)
    b.tap(286,40);b.event(15,0)
    b.tap(286,40);b.event(15,1)
    # Controls remain visible while the live image is changing.
    b.u.mem_write(0x0c600000,bytes([0xe0,7])*76800)
    expect(b.call('tirtc_ui_publish_frame',0x0c600000,320,240),0)
    b.step(3)
    assert b.call('air_call_controls_visible')
    count=len(b.actions)
    b.tap(145,115)
    assert len(b.actions)==count and b.call('air_call_controls_visible')
    b.tap(286,40);b.event(15,0)
    b.tap(286,40);b.event(15,1)
    b.tap(286,120);b.event(16,0)
    b.delay(3600);assert b.call('air_call_controls_visible')
    b.tap(94,124);assert b.call('air_call_controls_visible')
    b.hold(286,200);b.delay(4100)
    assert b.call('air_call_controls_visible')
    b.release();b.event(12,12)
    snapshot(13,2,0)
    b.tap(67,209);b.event(11,13)
    snapshot(14,1,0,False)
    b.hold(231,209);snapshot(14,4,0,False);b.release()
    b.event(32,14)
    b.tap(231,209);b.event(12,14)
    snapshot(14,0,0,False)
    b.show(0)
    b.ok('Touch call controls: superseded incoming, answer, reject, session camera, mute, late Cancel, hangup')


def setup(b):
    from setup_replay import run
    run(b)


def ai_turns(b):
    from ai_turns import run
    run(b)


CASES={
    'setup':setup,
    'ai_turns':ai_turns,
    'call_keys':call_keys,
    'calls_flow':calls_flow,
    'side_keys':side_keys,
    'room_backend':room_backend,
    'remote_backend':remote_backend,
    'ai_contacts':ai_contacts,
    'opus':opus,
    'arbitration':arbitration,
    'settings':settings,
    'network':network,
    'contacts':contacts,
    'group':group,
    'controls':controls,
    'recorder':recorder,
    'peer_audio':peer_audio,
}


def run(ui,which):
    b=Bench(ui)
    for case in (which or CASES):
        print('case',case,flush=True)
        CASES[case](b)
        b.clear()
    if not which:
        (ui.report/'hm-replay.json').write_text(json.dumps({
            'version':ui.ver,'type':'ARM offline','cases':b.checks,
            'case_ids':list(CASES),'image_sha256':hashlib.sha256(ui.image).hexdigest(),
            'synthetic':True,'hardware_exercised':False},indent=2)+'\n',encoding='utf-8')
