"""Run the shipped ARM audio path with deterministic fake DMA, queues and RTC I/O.
No device or network access. The caller sets up the ARM image and RTOS task stubs.
"""
import math
import struct

def check(ui, *, peers=False):
    from native_test import UC_ARM_REG_LR, UC_ARM_REG_SP, UC_ARM_REG_PC
    u, syms, call = ui.m.u, ui.sym, ui.m.call
    def replace(name, cb):
        if '__wrap_'+name in ui.sym:name='__wrap_'+name
        ui.hook(syms[name], cb)
    def put32(ptr, n):
        u.mem_write(ptr,struct.pack('<I',n & 0xffffffff))
    def get32(ptr):
        return struct.unpack('<I',u.mem_read(ptr,4))[0]
    def nop(*_):
        return 0

    # Install an adapter in the test's copied xt_services_t, not in the firmware.
    bm=0x20035000
    put32(get32(syms['xt'])+9*4,bm)
    board=[]
    def stub(index):
        addr=bm+128+4*index
        put32(bm+4*index,addr|1)
        u.mem_write(addr,b'\x70\x47')
        def command(_,arg,*_more):
            board.append((index,arg if index==11 else 0))
            return 0
        ui.hook(addr,command)
    for slot in (2,3,4,11):
        stub(slot)
    for name in ['xt_pcm_drain_input','xt_pcm_flush','xt_pcm_seal','xt_pcm_gain']:
        replace(name,nop)
    def priority(task,value,old,_):
        u.mem_write(old,b'\x0b')
        return 0
    replace('liot_rtos_task_change_priority',priority)
    replace('xQueueGenericCreate',lambda *_:1)
    replace('xt_pcm_state',lambda p,*_:u.mem_write(p,bytes(28)))
    # 16 kHz microphone tone at 500 Hz. The signal stays in the emulator.
    signal=struct.pack('<320h',*(int(3900*math.sin(math.pi*i/16)) for i in range(320)))
    def read_pair(p,far,t,_):
        u.mem_write(p,signal)
        u.mem_write(far,bytes(640))
        put32(t,ui.now)
        return 0
    replace('xt_pcm_read_pair',read_pair)
    playback=[]
    retries=[]
    def submit(p,n,*_):
        assert n==(peers.block_samples if peers else 320),('PCM size',n)
        block=bytes(u.mem_read(p,2*n))
        # Emulate one rejected submit, and insist on an identical, lossless retry.
        if not retries:
            retries.append(block)
            return 1
        if not playback:
            assert retries[0]==block
        playback.append(block)
        return 0
    replace('xt_pcm_push',submit)
    jobs=[]
    paused=[]
    sent=[]
    def enqueue(q,length,p,timeout):
        assert length>160 and length<2048
        assert len(jobs)<8, 'TX queue depth exceeded'
        jobs.append(bytes(u.mem_read(p,length)))
        return 0
    def dequeue(q,p,length,timeout):
        if not jobs:
            if timeout>10000:
                # Yield back to the emulator when the worker waits indefinitely.
                sp=u.reg_read(UC_ARM_REG_SP)
                assert 0x200e0000<=sp<0x200efff0
                paused.append((u.context_save(),sp,bytes(u.mem_read(sp,0x200efff0-sp))))
                u.reg_write(UC_ARM_REG_LR,0x200f0001)
            return 1
        item=jobs.pop(0)
        assert len(item)==length
        u.mem_write(p,item)
        return 0
    def pump():
        if not paused:
            call('tx_worker',0)
        else:
            # Resume the same worker so its local pairing state spans queue waits.
            state,sp,stack=paused.pop()
            u.mem_write(sp,stack)
            u.context_restore(state)
            u.emu_start(syms['liot_rtos_queue_wait']|1,0x200f0000,count=2000000)
            assert u.reg_read(UC_ARM_REG_PC)==0x200f0000
        assert len(paused)==1 and not jobs
    def send(owner,epoch,fmt,data):
        sid,media,flags,zero,ts,n=struct.unpack('<4B2I',u.mem_read(fmt,12))
        if peers:return peers.send(owner,epoch,sid,media,flags,zero,ts,bytes(u.mem_read(data,n)))
        assert (owner,epoch)==(2,generation)
        assert (sid,media,flags,zero)==(0,2,0,0)
        assert n in (160,320)
        block=bytes(u.mem_read(data,n))
        assert len(set(block))>=6
        sent.append((ts,block))
        return n
    replace('liot_rtos_queue_release',enqueue)
    replace('liot_rtos_queue_wait',dequeue)
    replace('demo_tirtc_send_audio',send)
    # Exercise the Air AI adapter for a cold start and immediate re-entry.
    # No local words or priming PCM may precede the first real downlink block.
    assert not [n for n in syms if 'local_ack' in n or n in {
        's_ack_female','s_ack_male','s_ack_voice','tirtc_ai_set_ack_voice'}]
    lease,delay,first=bm+2080,bm+2100,bm+2200
    for pass_id in (1,2):
        playback.clear();retries.clear();board.clear()
        assert call('demo_ai_audio_acquire',1,lease)==0
        assert call('demo_ai_audio_prepare_session',lease,7,8)==0
        put32(delay,0xDEADBEEF)
        assert call('demo_ai_audio_prewarm_session',lease,delay)==0
        assert get32(delay)==0 and not playback and not retries
        assert not [x for x in board if x[0]==11]
        block=struct.pack('<320h',*(pass_id*1300+i for i in range(320)))
        u.mem_write(first,block)
        assert call('demo_ai_audio_play',lease,first,320)!=0  # simulated busy DMA
        assert call('demo_ai_audio_play',lease,first,320)==0
        assert retries==[block] and playback==[block]
        assert call('demo_ai_audio_stop',lease)==0
        assert call('demo_ai_audio_release',lease)==0
    print('AI ARM no local ACK, no prewarm PCM, intact first block after DMA retry x2 OK',flush=True)
    def stats():
        call('air_call_counts',bm+1024)
        return struct.unpack('<4I',u.mem_read(bm+1024,16))
    def inject(epoch,ts,data,sid=0,media=2,flags=0):
        u.mem_write(bm+512,struct.pack('<4B2I',sid,media,flags,0,ts,len(data))+data)
        call('calls_audio_receive',2,epoch,bm+512,bm+524)
    def tick(ms):
        for _ in range(ms//5):
            ui.now+=5
            assert call('calls_audio_step',2,generation)==0
    def decode(encoded):
        # Independent ITU G.711 A-law expansion for checking decoded 8 kHz samples.
        x=encoded^0x55
        segment=(x>>4)&7
        value=(x&15)*16+8
        if segment:
            value=(value+256)<<(segment-1)
        return value if x&128 else -value

    assert call('calls_audio_start_service')==0
    assert call('calls_audio_start_service')==0
    call('calls_audio_set_config',8,8,1,1)
    if peers:
        peers.run(pump,retries,playback,jobs,decode)
        return
    assert call('calls_audio_start',2,0)!=0
    for generation,chunks,video in [(87,31,False),(88,33,True),(89,103,False)]:
        sent.clear()
        playback.clear()
        retries.clear()
        board.clear()
        assert not jobs
        assert call('calls_audio_start',2,generation)==0
        assert call('calls_audio_start',2,generation+1)!=0
        assert call('calls_audio_stop',2,generation-1)==0
        assert stats()==(0,0,0,0)
        if video:
            assert call('calls_audio_set_av_focus',1)==1
        start=ui.now
        # Test typical soft input through the real capture and A-law path
        # in both video and voice. Retain a loud-input reference as well.
        amp=3900 if generation==87 else 260
        signal=struct.pack('<320h',*(int(amp*math.sin(math.pi*i/16)) for i in range(320)))
        # Pump the actual capture, A-law encoder and call TX worker over a fake queue.
        for i in range(chunks):
            if jobs and (len(jobs)>=7 or (video and i>7 and len(jobs)>=6)):
                pump()
            call('capture_once',2)
            ui.now+=20
        assert jobs
        pump()
        assert not jobs
        sizes=[len(data) for _,data in sent]
        assert sizes==([160]+[320]*(chunks//2) if video else [160]*chunks),sizes
        assert stats()==(len(sent),0,0,0),stats()
        ts=start
        for at,data in sent:
            assert at==ts,(at,ts)
            ts+=len(data)//8
        # A packet for an expired call must neither reach nor poison the new queue.
        inject(generation-1,0,sent[0][1])
        assert stats()==(len(sent),0,0,0)
        for at,data in sent:
            inject(generation,at,data)
            tick(len(data)//8)
        tick(380)
        assert stats()==(len(sent),len(sent),chunks,0),stats()
        assert len(playback)==chunks and len(retries)==1
        pcm=struct.unpack('<%dh'%(320*chunks),b''.join(playback))
        payload=b''.join(value for _,value in sent)
        assert pcm[1::2]==tuple(decode(value) for value in payload)
        steady=pcm[1::2][-1600:]
        peak=max(abs(x)for x in steady)
        if amp==260:
            assert 2500<peak<7000 and sum(abs(x) for x in steady)//len(steady)>1400,peak
            print('WX ARM soft mic through G711', 'video' if video else 'voice',amp,peak)
        assert peak<25000
        # Wrong media, stream and sample-rate must be rejected. Mute gates both sides.
        for bad in [dict(sid=1),dict(media=1),dict(flags=1)]:
            inject(generation,0,sent[0][1],**bad)
        assert stats()==(len(sent),len(sent),chunks,3)
        assert call('calls_audio_set_session_controls',2,generation-1,0,0,0)!=0
        assert call('calls_audio_set_session_controls',2,generation,0,0,0)==0
        tick(200)
        inject(generation,0,sent[0][1])
        call('capture_once',2)
        assert stats()==(len(sent),len(sent),chunks,3) and not jobs
        assert call('calls_audio_set_session_controls',2,generation,1,1,1)==0
        tick(40)
        call('capture_once',2)
        assert len(jobs)==1
        if video:
            assert call('calls_audio_set_av_focus',0)==1
        assert call('calls_audio_stop',2,generation)==0
        assert not jobs
        assert call('calls_audio_stop',2,generation)==0
        assert [slot for slot,_ in board if slot in (2,3,4)]==[2,3,4]
        print('WX ARM audio', 'video' if video else 'voice',chunks,'blocks,',len(sent),
              'packets, codec, timing, PCM retry, mute and teardown OK',flush=True)
    # Drive both directions at once. Batch the TX worker irregularly and
    # deliver downlink audio packets 0-160 ms apart, preserving sample order.
    # This checks the queue and session handoff, not cellular packet loss.
    if 'air_call_watch' not in syms:
        return
    for generation,video in [(90,True),(91,False)]:
        sent.clear()
        playback.clear()
        retries.clear()
        board.clear()
        assert not jobs and call('calls_audio_start',2,generation)==0
        if video:assert call('calls_audio_set_av_focus',1)==1
        start=ui.now
        received=bytearray()
        intervals=[0,3,1,4,2,6,0,0,2,2,0,8,0,0,0,4]
        # 16 packets over 32 blocks of 20 ms. A late arrival from the
        # previous session at every burst must be harmless.
        assert sum(intervals)==2*len(intervals)
        next_due=0
        incoming=0
        for i in range(97):
            call('capture_once',2)
            if i%5 in (0,2):pump()
            while next_due<=i and incoming<48:
                chunk=bytes(((incoming*31+j*29)&255) for j in range(320))
                stamp=start+40*incoming
                inject(generation-1,stamp,chunk)
                inject(generation,stamp,chunk)
                received.extend(chunk)
                next_due+=intervals[incoming%len(intervals)]
                incoming+=1
            tick(20)
        if jobs:pump()
        tick(740)
        assert incoming==48 and len(playback)==96, (incoming,len(playback),stats())
        pcm=struct.unpack('<%dh'%(320*len(playback)),b''.join(playback))
        assert pcm[1::2]==tuple(decode(v) for v in received)
        assert stats()==(len(sent),48,96,0),stats()
        assert sum(len(d) for _,d in sent)==97*160
        t=start
        for stamp,d in sent:
            assert stamp==t,(stamp,t)
            t+=len(d)//8
        if video:assert call('calls_audio_set_av_focus',0)==1
        assert call('calls_audio_stop',2,generation)==0 and not jobs
        print('WX ARM concurrent jitter',generation,'97 TX blocks, 48 RX packets, 96 rendered, no stale audio OK',flush=True)

    # Optional longer test. Reuse the exact queue and worker continuations.
    from types import SimpleNamespace
    def start_audio(epoch, with_video):
        nonlocal generation
        generation=epoch
        sent.clear()
        playback.clear()
        retries.clear()
        board.clear()
        assert not jobs
        assert call('calls_audio_start',2,generation)==0
        if with_video:
            assert call('calls_audio_set_av_focus',1)==1
        assert stats()==(0,0,0,0)
    def stop_audio(with_video):
        if with_video:
            assert call('calls_audio_set_av_focus',0)==1
        assert call('calls_audio_stop',2,generation)==0 and not jobs
    def capture():
        call('capture_once',2)
    return SimpleNamespace(start=start_audio, stop=stop_audio, capture=capture,
            inject=inject, pump=pump, tick=tick, stats=stats, decode=decode,
            jobs=jobs, sent=sent, playback=playback)
