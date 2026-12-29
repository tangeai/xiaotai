"""Drive the linked HM call controller with local synthetic MQTT, JSON,
transport callbacks and media boundaries. No connections or credentials.
"""
import json
import struct


def run(b):
    call=b.call
    base=b.base
    mem=b.u.mem_write
    flow='tirtc_calls.c:'
    rt='tirtc_runtime.c:'
    active=b.heap()
    states=[];paths=[];connects=[];streams=[];starts=[];stops=[];buttons=[];commands=[]
    arrivals=[]
    context=struct.pack('<4I',7,8,9,0)
    def eq(got,want):
        assert got==want,(got,want,phase(),states[-3:],paths[-2:])
    def phase():return b.byte(flow+'s_phase')
    def uid():return b.read(b.sym[flow+'s_session'])
    def bound(p,*_):
        mem(p,struct.pack('<B27xI64s',6,8,b'fixture-air'))
    def identity(p,*_):
        mem(p,context)
        return 1
    def snapshot(p,*_):
        states.append(struct.unpack('<BB2xI',b.u.mem_read(p,8)))
    def request(service,method,path,body):
        path=b.string(path,64)
        data=json.loads(b.string(body,4096)) if body else {}
        paths.append(path)
        code=200
        if path=='/v1/device/profile':
            assert data['firmware_version']==b.ui.ver
            eq(data['hardware']['chip_model'],'EC718HM')
            reply={}
        elif path=='/v1/call/device/info':
            reply={'device_id':'peer','token':'fixture'}
        elif path=='/v1/call/request':
            eq(data['call_type'],'video' if video else 'audio')
            eq(data['targets'],['peer'])
            reply={'room_id':room}
        elif path=='/v1/voip/device/call':
            eq(data['wx_room_type'],'video' if video else 'voice')
            eq(data['wx_user_openid'],'peer')
            eq(data['device_id'],'fixture-air')
            code=0
            reply={'call_id':cid}
        else:
            assert path in ('/v1/call/hangup','/v1/call/cancel','/v1/call/reject'),path
            reply={}
        raw=json.dumps(dict(code=code,data=reply),separators=(',',':')).encode()+b'\0'
        assert len(raw)<b.stack(1)
        mem(b.stack(0),raw)
        b.w(b.stack(2),200)
        return 0
    def connect(owner,g,peer,access):
        eq(owner,2 if wx else 3)
        eq(b.string(peer,32),'peer')
        eq(b.stack(1),uid())
        connects.append((owner,g,uid()))
    def lookup(ident,is_wx,out,*_):
        eq(b.string(ident,20),'peer')
        eq(is_wx,int(wx))
        mem(out,struct.pack('<96s64s64s64sBB2x',b'peer',b'Peer',b'demo',b'A',1,wx)+context)
        return 1
    def job(*_):
        # Yield after one iteration of the linked HTTP worker.
        b.u.reg_write(b.ui.UC_ARM_REG_LR,0x200f0001)
    def libc_fraction(text,end,*_):
        # The base resolves strtod for long fractions through a chip ROM
        # service, outside this ELF. Keep the controller + cJSON on target
        # and supply only the declared aspect ratios for device and WeChat.
        raw=b.string(text,48)
        assert raw in ('1.3333333333333333','1.0'),raw
        lo,hi=struct.unpack('<II',struct.pack('<d',float(raw)))
        b.u.reg_write(b.ui.UC_ARM_REG_R1,hi)
        if end:b.w(end,text+len(raw))
        return lo
    def send(o,g,word,p):
        if ((word>>1)&0x7fff)==0x6a32:
            commands.append((word,bytes(b.u.mem_read(p,b.stack(0)))))
        return b.stack(0)+4
    def submitted(o,g,a,*_):
        streams.append((o,g,a))
    for sym,func in {
        'strtod':libc_fraction,
        'liot_true_rand':lambda *_:0x123456,
        'runtime_route_matches':lambda *_:1,
        'demo_binding_service_context':identity,
        'demo_binding_service_context_current':lambda p,*_:int(bytes(b.u.mem_read(p,16))==context),
        'demo_binding_get_snapshot':bound,
        'demo_binding_service_request_guarded':request,
        'demo_tirtc_service_request':lambda *_:0,
        'demo_tirtc_whip_connect':connect,
        'demo_tirtc_connect':connect,
        'demo_tirtc_subscribe_video':submitted,
        'demo_tirtc_subscribe_audio':submitted,
        'demo_tirtc_send_command':send,
        'demo_tirtc_disconnect':lambda *_:0,
        'tirtc_status_event':lambda *_:0,
        'tirtc_ui_publish_call':snapshot,
        'tirtc_contacts_lookup':lookup,
        'tirtc_group_suspend':lambda *_:0,
        'tirtc_ai_action':lambda *_:0,
        'tirtc_video_receive':lambda g,f,p,*_:arrivals.append(g),
        'tirtc_video_start':lambda o,g,w,inc: starts.append(('video',o,g,w,inc)),
        'tirtc_video_stop':lambda g,*_:stops.append(g),
        'tirtc_video_is_stopped':lambda *_:1,
        'tirtc_video_set_enabled':lambda g,v,*_:buttons.append((g,v)),
        'tirtc_video_get_snapshot':lambda p,*_:b.w(p,0),
        'calls_audio_start':lambda o,g,*_:starts.append(('audio',o,g)),
        'calls_audio_step':lambda *_:0,
        'calls_audio_defer_stop':lambda *_:0,
        'calls_audio_set_av_focus':lambda *_:1,
        'liot_rtos_task_change_priority':lambda t,p,out,*_:mem(out,bytes([12])),
        'liot_rtos_task_sleep_ms':job
    }.items():b.hook(sym,func)
    b.byte(rt+'s_ready',1)
    b.w(b.sym[flow+'s_task'],1)
    b.w(b.sym[flow+'s_http_task'],2)
    def step():
        b.ui.now+=25
        call(flow+'step')
    def http():
        call(flow+'http_worker',0)
        step()
    def action(k,v,extra=0,text=b''):
        mem(base,struct.pack('<BBBxI257s128s',k,10,0,v,text,str(extra).encode()))
        return call('app_ui_action',base,0)
    def signal(cancel=False,bad=False):
        if wx:
            payload=dict(wx_room_id=room,wx_call_id=cid,wx_user_openid='peer',
                         wx_room_type='video' if video else 'voice',peer_id='peer',
                         wx_user_nickname='Peer',token='fixture')
            if bad:payload.update(room_type='voice' if video else 'video')
        else:
            payload=dict(room_id=room,caller_id='peer',caller_name='Peer',
                         call_type='video' if video else 'audio')
            if bad:payload['call_type']='invalid'
        typ=('call_cancel' if wx else 'room_cancel') if cancel else 'call_incoming'
        mem(base,json.dumps(payload,separators=(',',':')).encode()+b'\0')
        mem(base+1500,typ.encode()+b'\0')
        mem(base+1520,(b'wx' if wx else b'device')+b'\0')
        root=call('cJSON_Parse',base)
        assert root
        call(flow+'mqtt_received',1,base+1500,base+1520,root,0)
        call('cJSON_Delete',root)
    def finish():
        for _ in range(8):
            b.ui.now+=240
            step()
            if phase()==0:break
            http()
        eq(phase(),0)
        assert not call('tirtc_calls_has_session')
        assert not active
        call('demo_tirtc_get_connection_snapshot',base)
        eq(b.u.mem_read(base,1)[0],0)

    step();http()
    eq(paths,['/v1/device/profile'])
    eq(b.byte(flow+'s_profile_valid'),1)
    seq=0
    for wx in (True,False):
        video=True
        room='cancel';cid='invalid'
        before=len(states)
        signal(bad=True);step()
        signal();signal(cancel=True);step()
        assert len(states)==before and not phase()
        for incoming in (True,False):
            for video,answer in ((0,False),(0,True),(1,True)):
                seq+=1
                owner=2 if wx else 3
                conn=0x20058000+seq
                room='room-'+str(seq);cid='call-'+str(seq)
                starts.clear();streams.clear();connects.clear();buttons.clear();stops.clear()
                if incoming:
                    signal();step()
                    eq(phase(),3)
                    eq(states[-1],(2,video,uid()))
                    assert action(10,uid()+1)
                    eq(action(10 if answer else 11,uid()),0)
                    step()
                    if answer and not wx:http()
                else:
                    eq(action(8+video,int(wx),text=b'peer'),0)
                    step()
                    eq(phase(),2)
                    if not answer:
                        eq(action(32,uid()),0)
                        step()
                    elif wx:
                        # A keyed invite received before the HTTP response
                        # must wait for the matching call ID.
                        signal();step();eq(phase(),2)
                        http();step()
                    else:
                        eq(call(flow+'accepted',conn),0)
                        eq(call(flow+'subscribe_audio',conn,10),0)
                        data=json.dumps(dict(room_id=room)).encode()
                        mem(base,data)
                        call(flow+'command_received',conn,0x2000,base,len(data))
                        step();eq(phase(),2);assert not starts
                        http()
                if not answer:
                    finish()
                    assert not starts and not connects
                    continue
                if incoming or wx:
                    eq(phase(),5)
                    eq(len(connects),1)
                    call(flow+'connect_callback',0,conn,uid())
                    if wx:call(flow+'command_received',conn,0x2000,0,0)
                    step()
                step()
                eq(phase(),7)
                gen=b.read(b.sym[flow+'s_generation'])
                assert gen
                expected=[('audio',owner,gen)]
                if video:expected.append(('video',owner,gen,int(wx),int(incoming)))
                eq(starts,expected)
                eq(streams,[(owner,gen,sid) for sid in ([0,1] if wx else [10,11])[:1+video]])
                eq(states[-1],(4,video,uid()))
                # Reproduce the narrow interval between confirmed subscription
                # and the UI's connected snapshot. A foreign, cancelled, or
                # pre-accept stream must never reach the JPEG worker.
                if wx and video:
                    test=base+3100
                    mem(test,struct.pack('<4B2I',1,65,1,0,100,64)+bytes(64))
                    arrivals.clear()
                    assert b.byte(flow+'s_video_started') and b.byte(flow+'s_peer_answered')
                    b.byte(flow+'s_phase',6)
                    for flag,invalid in [('s_video_started',0),('s_peer_answered',0),('s_stop_requested',1)]:
                        orig=b.byte(flow+flag)
                        b.byte(flow+flag,invalid)
                        call(flow+'video_received',conn,test,test+12)
                        b.byte(flow+flag,orig)
                    call(flow+'video_received',conn+8,test,test+12)
                    eq(arrivals,[])
                    call(flow+'video_received',conn,test,test+12)
                    eq(arrivals,[gen])
                    b.byte(flow+'s_phase',7)
                    call(flow+'video_received',conn,test,test+12)
                    eq(arrivals,[gen,gen])
                eq(action(32,uid()),0)
                step();eq(phase(),7)  # Late Cancel cannot hang up active media.
                assert action(11,uid()) and action(16,0,uid()+1)
                if video:
                    for v in (0,1):
                        eq(action(16,v,uid()),0)
                        step()
                        eq(buttons[-1],(gen,v))
                else:assert action(16,0,uid())
                if video and not wx:
                    # A legacy peer stays on Opus. Only an acknowledgement
                    # matching this exact session switches to A-law at 16 kHz.
                    word,offer=commands[-1]
                    assert len(offer)==12
                    assert not call('tirtc_dev_call_alaw16_tx',gen)
                    mem(base,offer)
                    call(flow+'command_received',conn+8,word|1,base,len(offer))
                    assert not call('tirtc_dev_call_alaw16_tx',gen)
                    if incoming:
                        call(flow+'command_received',conn,word|1,base,len(offer))
                        assert call('tirtc_dev_call_alaw16_tx',gen)
                    else:
                        b.ui.now+=4200
                        call(flow+'command_received',conn,word|1,base,len(offer))
                        assert not call('tirtc_dev_call_alaw16_tx',gen)
                if incoming:eq(action(12,uid()),0)
                else:call(flow+'command_received',conn,0x2001,0,0)
                finish()
                assert not call('tirtc_dev_call_alaw16_tx',gen)
                assert (gen in stops)==bool(video)
                call(flow+'disconnected',conn)
                step();eq(phase(),0)
    assert len(set(paths))>=5,paths
    b.byte(rt+'s_ready',0)
    b.w(b.sym[flow+'s_task'],0)
    b.w(b.sym[flow+'s_http_task'],0)
    b.ok('WX + DEV signaling x12: profile, incoming/outgoing, reject/cancel, early MQTT, room confirmation, A/V controls, local/remote end, re-entry')
