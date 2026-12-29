"""Drive the production AI worker one scheduling turn at a time in Unicorn.
All messages and PCM are local fixtures. No device, AI account or data service.
"""
import json
import struct


def run(b):
    from native_test import UC_ARM_REG_LR
    task='tirtc_ai.c:'
    call=b.call
    def addr(n):return b.sym[task+'s_'+n]
    def word(n,value):b.w(addr(n),value)
    def flag(n,value=None):return b.byte(task+'s_'+n,value)
    packets=[];commands=[];reads=[];play=[];drain=[];cuts=[]
    heap=b.heap()
    conn=112
    timestamp=[200]
    tail_done=[True]
    pressure=[0]
    yielded=[]
    sig=struct.pack('<320h',*(2400 if j%32<16 else -2400 for j in range(320)))
    def yield_once(*_):
        # Exit the forever loop at its RTOS wait boundary. Only the ARM
        # function's task stack is reset. Session state stays in the image.
        yielded.append(1)
        b.u.reg_write(UC_ARM_REG_LR,0x200f0001)
    def tick(dt=20):
        timestamp[0]+=dt
        n=len(yielded)
        call(task+'worker',0)
        assert len(yielded)==n+1 and flag('phase')==4,(flag('phase'),timestamp[0])
    toggle=[None]
    def read(lease,pcm,*_):
        reads.append(timestamp[0])
        b.u.mem_write(pcm,sig)
        if toggle[0]=="read":b.u.mem_write(addr("ui")+2,bytes([0]))
    def queued(owner,gen,out,_):
        b.w(out,pressure[0])
        if toggle[0]=="send":word("mic_capture_generation",b.read(addr("mic_capture_generation"))+1)
    def send(owner,gen,frame,buf):
        sid,mt,flags,_,t,n=struct.unpack('<4B2I',b.u.mem_read(frame,12))
        assert (owner,gen,sid,mt,flags)==(1,35,1,4,1) and 0<n<=640
        packets.append((t,bytes(b.u.mem_read(buf,n))))
        return n
    def msg(owner,gen,cmd,buf):
        assert (owner,gen,cmd)==(1,35,0x2100)
        commands.append(json.loads(bytes(b.u.mem_read(buf,b.stack(0)))))
    def clear(lease,out,*_):
        b.w(out,0)
        drain.append(timestamp[0])
    def sink(lease,pcm,n,*_):
        assert n==320
        play.append(bytes(b.u.mem_read(pcm,n*2)))
    def start(lease,pcm,n,out):
        b.w(out,0)
        sink(lease,pcm,n)
    def command(method,peer=conn,params=None):
        envelope={'jsonrpc':'2.0','method':method}
        if params is not None:envelope['params']=params
        raw=json.dumps(envelope,separators=(',',':')).encode()
        b.u.mem_write(b.base,raw)
        call(task+'command_received',peer,0x2100,b.base,len(raw))
    def receive(peer=conn):
        t,data=packets[0]
        b.u.mem_write(b.base,struct.pack('<4B2I',1,4,1,0,t,len(data))+data)
        call(task+'audio_received',peer,b.base,b.base+12)
    def noop(*_):return 0
    for k,v in {
        'liot_rtos_get_running_time':lambda *_:timestamp[0],
        'liot_rtos_task_sleep_ms':yield_once,'liot_rtos_semaphore_wait':yield_once,
        'demo_tirtc_set_feature_listener':noop,'tirtc_ui_publish_ai':noop,
        task+'route_current':lambda *_:1,task+'ready':lambda *_:1,
        'demo_ai_audio_is_ready':lambda *_:1,'demo_ai_audio_set_levels':noop,
        'demo_ai_audio_discard_capture_timed':clear,
        'demo_ai_audio_discard_capture':lambda *_:drain.append(timestamp[0]),
        'demo_ai_audio_record_20ms':read,'demo_tirtc_send_audio':send,
        'demo_tirtc_get_send_buffer_used':queued,'demo_tirtc_send_command':msg,
        'demo_ai_audio_play_done':lambda *_:tail_done[0],
        'demo_ai_audio_play':sink,'demo_ai_audio_play_warm':start,
        'demo_ai_audio_discard_playback':lambda *_:cuts.append(timestamp[0]),
    }.items():b.hook(k,v)
    assert call('demo_ai_opus_init')==0
    flag('phase',4);flag('want',1);flag('callbacks',1)
    word('request',66);word('running',66);word('generation',35);word('connection',conn)
    b.u.mem_write(addr('ui'),bytes([1,1,1,1,1,8,8,0]))
    def tx(dt=20):
        t,nr=len(packets),len(reads)
        tick(dt)
        assert not flag('capture_paused') and (len(packets),len(reads))==(t+1,nr+1),(t,nr,len(packets),len(reads),timestamp[0])
        assert packets[-1][0]==timestamp[0]
    tx()
    assert len(packets)==1 and not play and not commands
    assert call('tirtc_ai_interrupt')!=0
    command('round_start',conn+1)
    receive(conn+1)
    tx()
    assert len(packets)==2 and not play
    initial_drain=list(drain) # initial levels applied before first capture
    command('round_start')
    tx()
    tail_done[0]=False
    for _ in range(6):receive()
    tx()
    assert len(play)==6 and any(any(block) for block in play),len(play)
    for idx in range(50):
        # One real user caption group, with a repeat, amid AI playback.
        # The counters must ignore AI words and duplicate user fragments.
        if idx in (8,14,16):
            command('caption',params=dict(caption_type=int(idx==8),text='frame',
                       mode=0,utterance_id=('A' if idx==8 else 'B'),is_final=(idx==16)))
        receive()
        tx()
    assert b.read(addr('user_groups'))==1 and b.read(addr('user_play'))==1
    assert b.read(addr('rounds'))==1 and b.read(addr('cut_rx'))==0
    assert len(play)==56 and b.read(addr('duplex_play_tx'))>=50
    assert b.read(addr('duplex_tx'))>=52
    command('round_end')
    for _ in range(16):tx()
    assert flag('play_guard') and drain==initial_drain,(drain,initial_drain)
    tail_done[0]=True
    tx()
    assert not flag('play_guard')
    # The key still cuts the current reply only, with no interruption to TX.
    command('round_start')
    tx()
    assert call('tirtc_ai_interrupt')==0
    assert call('tirtc_ai_interrupt')!=0
    tx()
    assert [m['method'] for m in commands]==['interrupt'] and len(cuts)==1
    assert flag('drop_interrupted_audio')
    for _ in range(6):receive()
    tx()
    assert len(play)==56
    command('round_end')
    command('round_start')
    tx()
    assert not flag('drop_interrupted_audio')
    # An older key and cloud notice queued just before a boundary must not
    # interrupt a newer reply in the same connection.
    assert call('tirtc_ai_interrupt')==0
    command('round_end')
    command('round_start')
    command('interrupt')
    tx()
    assert len(commands)==1 and len(cuts)==1
    for _ in range(6):receive()
    tx()
    assert len(play)>56
    command('interrupt',conn+1)
    tx()
    assert len(cuts)==1
    command('interrupt')
    tx()
    assert len(cuts)==2 and len(commands)==1 and flag('drop_interrupted_audio')
    assert b.read(addr('duplex_remote_cuts'))==1
    before=len(play)
    command('interrupt')
    for _ in range(6):receive()
    tx()
    assert len(cuts)==2 and len(commands)==1 and len(play)==before
    command('round_start')
    tx()
    assert not flag('drop_interrupted_audio')
    for _ in range(6):receive()
    tx()
    assert len(play)>before
    # Congested sends do not starve the DAC or leak stale data on recovery.
    n=len(packets)
    pressure[0]=65536
    tick()
    assert len(packets)==n
    pressure[0]=0
    tx()
    # Mute switches during and after synchronous recording and on last
    # pre-send generation check must all suppress the current block.
    n=len(packets)
    toggle[0]='read'
    tick()
    toggle[0]=None
    tick()
    command('interrupt')
    tick()
    assert flag('capture_paused') and len(packets)==n and len(cuts)==2
    b.u.mem_write(addr('ui')+2,b'\x01')
    tx()
    toggle[0]='send'
    tick()
    assert len(packets)==n+1
    toggle[0]=None
    tx()
    # Terminal cloud tail is different from a normal reply. Stop upload.
    command('end_session')
    tail_done[0]=False
    n=len(packets)
    tick();tick()
    assert len(packets)==n and flag('remote_tail')
    flag('remote_tail',0)
    call('demo_ai_opus_deinit')
    assert not heap,heap
    flag('want',0);flag('callbacks',0);flag('phase',0)
    word('request',0);word('running',0);word('generation',0);word('connection',0)
    b.ok(f'AI duplex: {len(packets)} Opus TX, {len(play)} RX, continuous PA overlap and DMA tail, local/cloud cuts, mute races, generation, congestion, end')
