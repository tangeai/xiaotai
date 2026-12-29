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
import struct,re
m,u,sym=ui.m,ui.u,ui.sym
def read(addr,n=1):return struct.unpack('<%dI'%n,u.mem_read(addr,4*n))
def word(p,v):u.mem_write(p,struct.pack('<I',v))
abi=(q.parent/'openkit/board/square_abi.h').read_text()
addr={name:int(x,16)&~1 for name,x in re.findall(r'#define SQ_(\w+) 0x([0-9a-f]+)u',abi)}
assert len(addr)==6
for name,j,x in re.findall(r'\(SQ_(\w+)-1u\)\)\[(\d+)\]!=0x(\w+)u',abi):
    assert struct.unpack('<H',u.mem_read(addr[name]+int(j)*2,2))[0]==int(x,16)
# Compare every one of the 36,864 source luma positions and 18,432 chroma pairs.
raw,surf,outs=0x0c600000,0x0c640004,0x0c690000
frame=b''.join(bytes(((x*2+y)&255,(x^y)&255,(x*2+1+y)&255,(3*x+5*y)&255)) for y in range(240) for x in range(160))
u.mem_write(raw,frame)
guard=bytes([0xc9])*64
u.mem_write(surf-64,guard);u.mem_write(surf+153600,guard)
expected=bytearray()
for y in range(215,23,-1):
    for x in range(127,31,-1):
        i=y*640+4*x
        expected.extend((frame[i+2],frame[i+1],frame[i],frame[i+3]))
assert len(expected)==73728
assert m.call('air_square_pack',surf,raw)==0
assert bytes(u.mem_read(surf,73728))==expected
assert bytes(u.mem_read(raw,len(frame)))==frame
for target,source in ((raw,raw),(surf,0),(0,raw),(surf+2,raw),(surf,raw+1)):
    assert m.call('air_square_pack',target,source)==0xffffffff
assert bytes(u.mem_read(raw,len(frame)))==frame
print('YUYV 320x240 -> 192x192: all pixels, crop, 180 rotation, chroma order, alignment and input lease OK',flush=True)
api=read(sym['xt'])[0]
v=0x20038900;word(api+44,v)
def replace(idx,cb):
    a=v+100+4*idx
    u.mem_write(a,b'\x70\x47');word(v+4*idx,a+1);ui.hook(a,cb)
counts=dict(open=0,acquire=0,release=0,create=0,destroy=0,encode=0)
fault=['']
def opened(w,h,q,_):
    assert w==320 and h==240
    counts['open']+=1;return 0
def borrow(p,a,small,_):
    assert small==1
    if fault[0]=='busy':return 1
    counts['acquire']+=1;word(p,raw);word(a,3580);return 0
def release(*args):counts['release']+=1;return 0
def create(*args):counts['create']+=1;return counts['create']+32
def destroy(*args):counts['destroy']+=1;return 0
def setup(handle,p,n,_):
    assert read(p,4)[:3]==(1,192,192) and 1<=read(p,4)[3]<=100
    word(n,77825 if fault[0]=='large' else 73728)
    return 0
jpeg=(q.parent/'openkit/tests/hardware/square192.jpg').read_bytes()
def encode(h,p,b,n):
    counts['encode']+=1
    assert counts['acquire']==counts['release']
    fmt,w,ht,plane,p1,p2=read(p,6)
    assert (fmt,w,ht,p1,p2)==(1,192,192,0,0) and not plane%32
    assert bytes(u.mem_read(plane,73728))==expected
    assert not b%32 and b>=plane+73728+64 and read(n)[0]==77824
    assert b+77824+64<=surf+153600
    u.mem_write(b,jpeg+b'\0'*7);word(n,len(jpeg)+7)
    if fault[0]=='badend':u.mem_write(b+len(jpeg)-2,b'XX')
    if fault[0]=='guard':u.mem_write(b+77824,b'!')
    return 0
replace(0,lambda *_:1234);replace(2,opened);replace(6,lambda *_:surf)
for name,cb in dict(xt_sensor_yuyv=borrow,xt_sensor_return=release,JpegE_Create=create,
    JpegE_Destroy=destroy,JpegE_SetParam=setup,JpegE_Encode=encode).items():ui.hook(addr[name],cb)
def run(name,*a):return (m.call('air_square_'+name,*a)+2**31)%2**32-2**31
assert run('open',320,240,18)==-640
assert run('open',192,192,18)==0
for problem,ret in (('busy',1),('',0),('badend',-609),('',0),('guard',-608)):
    fault[0]=problem
    assert run('encode',outs)==ret,(problem,ret,counts)
    if not ret:
        p,n,w,h,scale,us,age=struct.unpack('<IIHHIII',u.mem_read(outs,24))
        assert n==len(jpeg) and (w,h,age)==(192,192,3580)
        assert bytes(u.mem_read(p,n))==jpeg
    assert counts['acquire']==counts['release']
fault[0]='large';assert run('open',192,192,15)==-644
fault[0]='';assert run('open',192,192,17)==0
run('close');run('close')
assert counts==dict(open=1,acquire=4,release=4,create=3,destroy=3,encode=4),counts
assert bytes(u.mem_read(surf-64,64))==bytes(u.mem_read(surf+153600,64))==guard
assert run('encode',outs)==-645
print('PASS fixed BSP signatures, QVGA lease, square encoder format and bounds, retry, EOI trim, cleanup',counts)
