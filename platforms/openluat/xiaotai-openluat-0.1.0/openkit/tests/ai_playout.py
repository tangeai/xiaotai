"""Opus media-worker playout under injected arrival jitter. Synthetic 16 kHz,
no device or network. The ARM worker drives capture and playback. Boundaries
are a fake DAC FIFO, clock and TIRTC transport. Deadlines use 20 ms quanta."""
import sys,struct,json,types
from collections import deque
from duplex_routes import u,m,sym,w,clock,hook,io,api,report,yes
from arm_echo import elf,digest
from native_test import UC_ARM_REG_LR
from hm_replay import Bench
assert __debug__
b=Bench(types.SimpleNamespace(m=m,elf=elf,u=u,hook=hook,sym=sym,step=yes,press=yes))
heap=b.heap();task='tirtc_ai.c:'
def addr(n):return b.sym[task+'s_'+n]
def word(n,val):w(addr(n),val)
def flag(n,val):b.byte(task+'s_'+n,val)
call=m.call;p=0x0c606000
assert call('demo_ai_opus_init')==0
u.mem_write(p,struct.pack('<320h',*(2400 if i%32<16 else -2400 for i in range(320))))
length=call('demo_ai_opus_encode_20ms',p,p+1024,640)
assert 0<length<=640
wire=bytes(u.mem_read(p+1024,length))
call('demo_ai_opus_deinit')
lease=addr('lease')
assert api('acquire',1,lease)==api('prepare_session',lease,10,8)==0
fifo=deque();sent=[];submitted=[];yields=[]
def push(buf,n,*_):
    assert n==320 and len(fifo)<26
    fifo.append(clock[0]);submitted.append(clock[0])
def pair(mic,dac,at,*_):
    u.mem_write(mic,bytes(640));u.mem_write(dac,bytes(640));w(at,clock[0])
def state(buf,*_):
    u.mem_write(buf,struct.pack('<7I',len(sent),len(submitted),len(fifo)*320,len(submitted)*320,0,0,0))
def boundary(*_):
    yields.append(clock[0]);u.reg_write(UC_ARM_REG_LR,0x200f0001)
io.update(xt_pcm_push=push,xt_pcm_flush=lambda *_:fifo.clear(),xt_pcm_read_pair=pair,
          xt_pcm_state=state,liot_rtos_task_sleep_ms=boundary)
def tx(owner,generation,frame,buf):
    sid,media,flags,_,t,n=struct.unpack('<4B2I',u.mem_read(frame,12))
    assert (owner,generation,sid,media,flags)==(1,35,1,4,1) and 0<n<=640
    sent.append(t)
    return n
for k,f in {'liot_rtos_get_running_time':lambda *_:clock[0],'liot_rtos_semaphore_wait':boundary,
    'demo_tirtc_set_feature_listener':yes,'tirtc_ui_publish_ai':yes,task+'route_current':lambda *_:1,
    task+'ready':lambda *_:1,'demo_tirtc_send_audio':tx,'demo_tirtc_get_send_buffer_used':lambda x,y,o,z:w(o,0)}.items():b.hook(k,f)
assert call('demo_ai_opus_init')==0
flag('phase',4);flag('want',1);flag('callbacks',1)
word('request',66);word('running',66);word('generation',35);word('connection',112)
u.mem_write(addr('ui'),bytes([1,1,1,1,1,10,8,0]))
def event(kind):
    d=json.dumps({'jsonrpc':'2.0','method':kind},separators=(',',':')).encode()
    u.mem_write(p,d);call(task+'command_received',112,0x2100,p,len(d))
def tick():
    clock[0]+=20;call(task+'worker',0)
    assert len(sent)==len(yields) and sent[-1]==clock[0], (clock[0],sent[-1])
def block(i):
    u.mem_write(p,struct.pack('<4B2I',1,4,1,0,20*i,len(wire))+wire)
    call(task+'audio_received',112,p,p+12)
def probe(delay_ms,n):
    assert not fifo
    event('round_start')
    before=clock[0];offset=len(submitted);j=0;played=0;miss=0;starve=0;worst=0;peak=0
    for i in range(n+40):
        while j<n and max(j,14+delay_ms//20 if j>=14 else 0)<=i:
            block(offset+j);j+=1
        tick();peak=max(peak,len(fifo))
        if fifo:
            fifo.popleft();played+=1;starve=0
        elif 0<played<n:
            miss+=1;starve+=1;worst=max(worst,starve)
        if played==n:break
    assert played==n and len(submitted)==offset+n and j==n
    event('round_end')
    for _ in range(10):tick()
    first=submitted[offset]-before-20
    print('arrival_jitter_ms',delay_ms,'blocks',n,'start_ms',first,'empty_slots',miss,'longest_ms',20*worst,'peak_fifo',peak,flush=True)
    assert first<=160 and peak<=26
    return miss
print('AI playout linked ARM',digest,flush=True)
r=[probe(j,36)for j in (0,60,80,100,120,200)]
assert probe(0,2)==0
assert all(b-a==20 for a,b in zip(sent,sent[1:])) and len(sent)==len(yields)
assert api('stop',lease)==api('release',lease)==0
call('demo_ai_opus_deinit')
assert not heap and not fifo
print('all frames played; continuous uplink blocks',len(sent),'empty slots',r,flush=True)
if '--baseline' not in sys.argv:
    assert not any(r[:4]) and r[4]>0 and r[5]>r[4],r
