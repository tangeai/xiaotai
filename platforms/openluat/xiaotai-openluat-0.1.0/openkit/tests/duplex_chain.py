"""Air AI integrated Opus downlink -> modeled DAC -> echo + near speech ->
ADC -> linked AEC -> Opus uplink. No external connections or raw audio files."""
import struct,random,math,json,types
from collections import deque
from duplex_routes import u,m,sym,w,clock,hook,io,api,report,yes,calls
from arm_echo import elf,energy,digest
from native_test import UC_ARM_REG_LR,UC_ARM_REG_R0,UC_HOOK_CODE
from hm_replay import Bench
from duplex_signals import band,dot
assert __debug__
b=Bench(types.SimpleNamespace(m=m,elf=elf,u=u,hook=hook,sym=sym,step=yes,press=yes))
heap=b.heap()
task='tirtc_ai.c:'
def addr(n):return b.sym[task+'s_'+n]
def word(n,val):w(addr(n),val)
def flag(n,val):b.byte(task+'s_'+n,val)
call=m.call
p=0x0c606000
shape=struct.Struct('<320h')
wire=[]
# Encode the far source independently before opening the board role.
r=random.Random(773)
far=band(r,320*126,13500)
near=band(r,320*180,8500)
assert call('demo_ai_opus_init')==0
for i in range(0,len(far),320):
    u.mem_write(p,shape.pack(*far[i:i+320]))
    n=call('demo_ai_opus_encode_20ms',p,p+1024,640)
    assert 0<n<=640,n
    wire.append(bytes(u.mem_read(p+1024,n)))
call('demo_ai_opus_deinit')
assert not heap
lease=addr('lease')
assert api('acquire',1,lease)==api('prepare_session',lease,8,8)==0
fifo=deque()
render=[0]*320
adc=[];sent=[];preopus=[];yields=[];out=[]
def push(buf,n,*_):
    assert n==320
    fifo.append(list(shape.unpack(u.mem_read(buf,640))))
    out.append(clock[0])
def flush(*_):fifo.clear()
def pair(mic,dac,at,*_):
    slot=len(adc)//320
    played=fifo.popleft() if fifo else [0]*320
    pos=len(render);render.extend(played)
    echo=[render[i-137]//2+render[i-199]//8 for i in range(pos,pos+320)]
    x=[s+(near[slot*320+i] if 87<=slot<118 else 0) for i,s in enumerate(echo)]
    adc.extend(x)
    u.mem_write(mic,shape.pack(*x));u.mem_write(dac,shape.pack(*played))
    w(at,clock[0])
def state(buf,*_):
    u.mem_write(buf,struct.pack('<7I',len(adc)//320,len(out),len(fifo)*320,len(out)*320,0,0,0))
def boundary(*_):
    yields.append(clock[0]);u.reg_write(UC_ARM_REG_LR,0x200f0001)
io.update(xt_pcm_push=push,xt_pcm_flush=flush,xt_pcm_read_pair=pair,xt_pcm_state=state,liot_rtos_task_sleep_ms=boundary)
def tx(owner,generation,frame,buf):
    sid,media,flags,_,t,n=struct.unpack('<4B2I',u.mem_read(frame,12))
    assert (owner,generation,sid,media,flags)==(1,35,1,4,1) and 0<n<=640
    sent.append(t)
    return n
def before_encode(cpu,at,size,user):
    preopus.extend(shape.unpack(cpu.mem_read(cpu.reg_read(UC_ARM_REG_R0),640)))
target=sym['demo_ai_opus_encode_20ms']&~1
u.hook_add(UC_HOOK_CODE,before_encode,begin=target,end=target)
for k,f in {'liot_rtos_get_running_time':lambda *_:clock[0],'liot_rtos_semaphore_wait':boundary,
    'demo_tirtc_set_feature_listener':yes,'tirtc_ui_publish_ai':yes,task+'route_current':lambda *_:1,
    task+'ready':lambda *_:1,'demo_tirtc_send_audio':tx,'demo_tirtc_get_send_buffer_used':lambda x,y,o,z:w(o,0)}.items():b.hook(k,f)
assert call('demo_ai_opus_init')==0
flag('phase',4);flag('want',1);flag('callbacks',1)
word('request',66);word('running',66);word('generation',35);word('connection',112)
u.mem_write(addr('ui'),bytes([1,1,1,1,1,8,8,0]))
def event(kind):
    data=json.dumps({'jsonrpc':'2.0','method':kind},separators=(',',':')).encode()
    u.mem_write(p,data)
    call(task+'command_received',112,0x2100,p,len(data))
def receive(i):
    pkt=wire[i]
    u.mem_write(p,struct.pack('<4B2I',1,4,1,0,i*20,len(pkt))+pkt)
    call(task+'audio_received',112,p,p+12)
print('ARM AI chain',digest)
event('round_start')
# A 120 ms network prebuffer and 20 ms audio ticks. DMA placeholder for
# two not-yet-filled slots. No microphone, loudspeaker or server accessed.
fifo.extend(([0]*320,[0]*320))
for i in range(5):receive(i)
for i in range(154):
    if i+5<len(wire):receive(i+5)
    if i==121:event('round_end')
    clock[0]+=20
    call(task+'worker',0)
    assert len(yields)==i+1 and len(sent)==i+1 and sent[-1]==clock[0],(i,len(yields),len(sent))
assert not fifo and len(out)==len(wire)
assert len(preopus)==len(adc)==len(sent)*320
solo=slice(60*320,87*320);both=slice(95*320,118*320)
db=10*math.log10(energy(adc[solo])/max(1,energy(preopus[solo])))
gain=dot(near[both],preopus[both])/energy(near[both])
assert api('stop',lease)==api('release',lease)==0
call('demo_ai_opus_deinit')
assert not heap,heap
print('ARM integrated',len(out),'decoded',len(sent),'encoded',b.read(addr('duplex_play_tx')),'TX during queued reply',calls[0],'AEC blocks',round(db,2),'dB',round(gain,3),'near gain')
assert b.read(addr('duplex_play_tx'))>=120 and len(sent)==154
assert report['live.aec.paired']>=120 and report['live.aec.errors']==report['live.aec.resets']==0
assert db>=12 and .72<=gain<=1.28
