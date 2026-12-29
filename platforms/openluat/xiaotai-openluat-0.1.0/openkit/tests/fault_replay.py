"""Exercise the fault recorder in an ARM emulator only. No device I/O.
A fake receiver stands in for the normal non-returning reset handler.
"""
import sys,struct
from pathlib import Path
work=Path(sys.argv[1])
sys.path[:0]=[str(work/'test-env'),str(work.parent/'customer/tools')]
from native_test import (Machine,UC_HOOK_CODE,UC_ARM_REG_R0,UC_ARM_REG_R1,
    UC_ARM_REG_R2,UC_ARM_REG_R3,UC_ARM_REG_SP,UC_ARM_REG_PC,UC_ARM_REG_LR)
from images import pkg_read
b=work/'dist/base'
m=Machine((b/'debug/airbase.elf').read_bytes(),pkg_read((b/'airbase.binpkg').read_bytes())['AP'])
if 'xt_trace_boot' not in m.syms:
    print('No RAM recorder on this older base')
    sys.exit(0)
seen={}
original=[]
def capture(uc,pc,size,which):
    if which=='xt_report':
        k=bytes(uc.mem_read(uc.reg_read(UC_ARM_REG_R0),40)).split(b'\0')[0].decode()
        seen[k]=uc.reg_read(UC_ARM_REG_R1)
    else:
        last=struct.unpack('<I',uc.mem_read(uc.reg_read(UC_ARM_REG_SP),4))[0]
        original.append(tuple(uc.reg_read(r) for r in (UC_ARM_REG_R0,UC_ARM_REG_R1,
                           UC_ARM_REG_R2,UC_ARM_REG_R3))+(last,))
    uc.reg_write(UC_ARM_REG_PC,uc.reg_read(UC_ARM_REG_LR))
for name in ['xt_report','excepEcAssert']:
    pc=m.syms[name]&~1
    m.u.hook_add(UC_HOOK_CODE,capture,name,begin=pc,end=pc)
args=(0x8e0000,398,21,22,23)
assert 0<m.syms['side_a']<65536-36
assert 0x400000<m.syms['side_m']<0x428000-36
m.call('xt_trace_boot',2)
assert seen=={'diag.retained':0}
for clear,ok in [((),1),(('a',),1),(('m',),1),(('a','m'),0)]:
    m.call('xt_trace_point',16,61000,747,672)
    m.call('__wrap_excepEcAssert',*args)
    assert original.pop()==args
    for bank in clear:
        m.u.mem_write(m.syms['side_'+bank]+12,b'\xff\xff\xff\xff')
    seen.clear()
    m.call('xt_trace_boot',5)
    assert seen['diag.saved']==ok,seen
    if ok:
        assert [seen['diag.'+k] for k in ['line','pc','phase','ms','sent','received']]==[
                398,0x200f0001,16,61000,747,672],seen
    else:
        assert 'diag.pc' not in seen
    seen.clear()
    m.call('xt_trace_boot',5)
    assert seen=={'diag.retained':3,'diag.saved':0},seen
print('ARM trace: args passed through, two RAM banks, corruption rejection, clear on boot OK')

# A second independent test covering the actual .36 exception marker path,
# the camera state machine and the channel-specific USB transport gate.
if 'xt_diag_prepare' not in m.syms:
    sys.exit(0)
u=m.u
R0,R1,R2=UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2
def put(key,v,plus=0):
    u.mem_write(m.syms[key]+plus,struct.pack('<I',v & 0xffffffff))
def word(key,plus=0):
    return struct.unpack('<I',u.mem_read(m.syms[key]+plus,4))[0]
def intercept(name,fn):
    def cb(uc,pc,size,ctx):
        v=fn(uc.reg_read(R0),uc.reg_read(R1),uc.reg_read(R2))
        uc.reg_write(R0,v&0xffffffff)
        uc.reg_write(UC_ARM_REG_PC,uc.reg_read(UC_ARM_REG_LR))
    pc=m.syms[name]&~1
    u.hook_add(UC_HOOK_CODE,cb,fn,begin=pc,end=pc)
# The APP loader has already validated the CRC before this init hook.
# Program a synthetic short image. Its dedicated sector must be the only
# target even if another region is erased or a header/footer is damaged.
start=0xb50000
payload=0x4800
relative=0x5000
base=start+relative
off=base-0x800000
erased=bytes([255])*4096
writes=[]
cfg={'mode':4,'abi':0x3098192}
intercept('BSP_GetPlatConfigItemValue',lambda *_:cfg['mode'])
intercept('xt_base_crc',lambda *_:cfg['abi'])
def setup_image():
    h=[0x31505458,64,65536,payload,0,cfg['abi'],0,0,0,0,0,0,start,0,0,0]
    u.mem_write(start,struct.pack('<16I',*h))
    u.mem_write(start+64+payload-16,struct.pack('<4I',0x31474458,relative,(~relative)&0xffffffff,4096))
    u.mem_write(base,erased)
def sink(ptr,addr,n):
    assert n==32 and addr==off,(hex(addr),n)
    assert bytes(u.mem_read(base,n))==erased[:n]
    writes.append(addr)
    u.mem_write(base,bytes(u.mem_read(ptr,n)))
    return 0
intercept('FLASH_write',sink)
def boot(ap):
    seen.clear()
    m.call('xt_trace_boot',ap)
    m.call('xt_diag_prepare',ap)
    return seen.get('diag.reserve')
def fault(phase,write=False):
    n=len(writes)
    m.call('xt_trace_point',phase,61000,747,672)
    m.call('__wrap_excepEcAssert',*args)
    assert original.pop()==args
    assert writes[n:]==([off] if write else []),(writes,n)
setup_image()
cfg['mode']=1
assert boot(2) is None
fault(16)
cfg['mode']=4
for pos in [0,4,8,12,20,48,52,56,payload+48,payload+52,payload+56,payload+60]:
    setup_image()
    u.mem_write(start+pos,b'\xdd\xcc\xbb\xaa')
    assert boot(2)==0xfffffffe,(pos,seen)
    fault(16)
setup_image()
for phase in (0,1,9,20,0xffffffff):
    assert boot(2)==1,seen
    fault(phase)
for ap in (4,5):
    assert boot(ap)==0
    fault(16)
for pos in (0,63,4095):
    setup_image()
    u.mem_write(base+pos,b'\x01')
    assert boot(2)==0xffffffff,seen
    fault(16)
setup_image()
assert boot(2)==1
u.mem_write(start+payload+52,b'\x11')
fault(16)
setup_image()
assert boot(2)==1
u.mem_write(base,b'\x01')
fault(16)
setup_image()
assert boot(2)==1
fault(16,True)
fault(16)
assert bytes(u.mem_read(base+32,4096-32))==erased[32:]
assert boot(5)==0
assert [seen['diag.prev_'+k] for k in ('slot','pc','line','ipsr','phase','ms','tx','rx')]==[
    1,0x200f0001,398,0,16,61000,747,672],seen
fault(16)
assert boot(2)==0 and 'diag.prev_pc' not in seen
cfg['abi']+=1
assert boot(5)==0xfffffffe and 'diag.prev_pc' not in seen
cfg['abi']-=1
u.mem_write(base+20,b'\x41\x03')
assert boot(2)==0xffffffff
fault(16)
assert writes==[off]
print('ARM fatal marker: APP only, guarded headers, exact address, one shot, damaged/occupied/refused, reset arguments OK')

# Verify every output component of the linked scaler against independent
# source coordinates. Two synthetic frames have different chroma and edges.
src,dst=0x0c430000,0x0c480000
for phase in (0,87):
    raw=bytes(((i*73+(i//640)*35+(i//113)*7+phase)&255) for i in range(320*240*2))
    u.mem_write(src,raw)
    u.mem_write(dst-64,b'\xa5'*(192*144*2+128))
    m.call('qvga_thumbnail',dst,src)
    assert bytes(u.mem_read(src,len(raw)))==raw
    expected=bytearray()
    for y in range(144):
        top=(y*320//192)*640
        for x in range(0,192,2):
            def luma(xpos):
                k=top+2*(xpos*320//192)
                return (sum(raw[k+i] for i in (0,2,640,642))+2)//4
            def chroma(i):
                k=top+4*((x+1)*160//192)+i
                return (raw[k]+raw[k+640]+1)//2
            expected.extend((luma(x),chroma(1),luma(x+1),chroma(3)))
    assert bytes(u.mem_read(dst-64,len(expected)+128))==b'\xa5'*64+expected+b'\xa5'*64
print('ARM scaler: QVGA to 192x144, YUYV 110592 bytes, input and guards intact OK')

channels=[]
intercept('am_usb_direct_output',lambda a,b,c:channels.append((a,b,c)) or 11)
for gate,drain in [(0,0),(1,0),(0,1),(3,1)]:
    put('stats',gate);put('stats',drain,20)
    for idx in (1,2,3):
        suppressed=idx==1 and (gate or drain)
        channels.clear()
        assert m.call('__wrap_am_usb_direct_output',idx,0x20018000,63)==(0 if suppressed else 11)
        assert channels==([] if suppressed else [(idx,0x20018000,63)])
print('ARM USB: channel 1 only while gated or draining OK')

# Exercise the same compiled ISR and slot ownership transitions with
# discontinuities injected while a real emulated consumer owns a frame.
config=[]
dma=[]
tick=26_000_000
def setup(a,b,c):
    config.append(struct.unpack('<IHH4B',u.mem_read(b,12)))
    assert c==m.syms['frame_irq']|1
    return a
intercept('luat_camera_setup',setup)
intercept('luat_rtos_task_sleep',lambda *_:0)
intercept('soc_get_poweron_time_tick',lambda *_:tick)
intercept('luat_camera_continue_with_buffer',lambda a,b,c:dma.append(b) or 0)
for q in (0,1):
    m.call('xt_sensor_qvga',q)
    assert m.call('open_bus',0)==0
    assert config[-1]==((24000000,320,240,0,1,1,3) if q else
                        (24000000,640,480,0,0,0,0)),config
buf0,buf1,out=0x0c430000,0x0c480000,0x20012000
put('raw',buf0);put('raw',buf1,4)
for k,v in dict(published=-1,receiving=0,running=1,priming=1,borrowed=0).items():
    put(k,v)
def irq(*events,ms=66):
    global tick
    tick=(tick+ms*26000)&0xffffffff
    for n in events:
        assert m.call('frame_irq',n,0)==0
def hold(ptr):
    assert m.call('xt_sensor_yuyv',out,out+4,1)==0
    assert struct.unpack('<I',u.mem_read(out,4))[0]==ptr
    assert word('published')==0xfffffffe
irq(0,1,2)
assert dma==[buf0] and word('published')==0xffffffff,(dma,word('published'))
irq(0,1,2)
assert dma[-1]==buf1
hold(buf0)
# SOF jump, hardware fault and very short DMA interval all discard the
# suspect buffer and select the other, still DMA-owned buffer on resync.
for n,events,dt in [(1,(0,1,0,1,2),66),(2,(0,3,1,2),66),(3,(0,1,2),15)]:
    irq(*events,ms=dt)
    assert dma[-1]==0 and word('rejected')==n,(dma,n)
    irq(0,1,2)
    assert dma[-1]==buf1 and word('priming')==0
    irq(0,1,2)
    assert dma[-1]==buf1 and word('published')==0xfffffffe
assert buf0 not in dma[1:]
m.call('xt_sensor_return')
irq(0,1,2)
assert dma[-1]==buf0
hold(buf1)
m.call('xt_sensor_return')
irq(0,1,2)
irq(0,1,2)
hold(buf1)
m.call('xt_sensor_return')
put('running',0)
last=len(dma)
irq(0,1,2,3)
assert len(dma)==last
print('ARM camera: VGA/QVGA, discontinuity/error/short DMA, held slot, re-prime, latest and stop OK')
