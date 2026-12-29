"""Trace one compiled thumb call at a time. The instruction counts are
emulation estimates only. They are NOT measured CPU time or a load guarantee."""
from arm_echo import m,u,sym,digest
from unicorn import UC_HOOK_BLOCK
from collections import Counter
import struct,random
visits=Counter()
top=0x200efff0
size=32768
sentinel=bytes([0xA5])*size
def tally(cpu,addr,n,x):
    visits[(addr,n)]+=1
cb=u.hook_add(UC_HOOK_BLOCK,tally)
def measure(title,fn,*args):
    u.mem_write(top-size,sentinel)
    visits.clear()
    rc=m.call(fn,*args)
    footprint=bytes(u.mem_read(top-size,size))
    high=size-len(footprint)+len(footprint.lstrip(b'\xa5'))
    count=0;per=Counter()
    for (addr,n),times in visits.items():
        if n<=0 or n>2048:continue
        op=u.mem_read(addr,n)
        pos=0
        while pos<n-1:
            wide=(op[pos+1]>>3)>=29
            count+=times
            pos+=4 if wide else 2
    print(title,'approx. instructions',count,'stack span',high,'bytes')
    assert high<4096 and count>=1000
    return rc
print(digest)
assert measure('init','air_echo_reset')==0
p=0x0c600000
rng=random.Random(226)
def block(far,mic,trace=False):
    u.mem_write(p,struct.pack('<320h',*mic))
    u.mem_write(p+1024,struct.pack('<320h',*far))
    if trace:measure(trace,'air_echo_apply',p,p+1024)
    else:m.call('air_echo_apply',p,p+1024)
block([0]*320,[4]*320,'silence')
for i in range(8):
    far=[rng.randint(-8000,8000) for j in range(320)]
    block(far,[rng.randint(-3200,3200) for j in range(320)],'independent' if i in [0,6] else False)
m.call('air_echo_reset')
for i in range(50):
    far=[rng.randint(-8000,8000) for j in range(320)]
    block(far,[x//3 for x in far],{0:'locking',1:'tracking',30:'converged',49:'converged2'}.get(i))
assert m.call('air_echo_faults')==0
m.call('air_echo_close')
assert measure('init_g711','air_echo_reset_g711')==0
rng=random.Random(226)
for i in range(8):
    far=[rng.randint(-8000,8000) for j in range(320)]
    block(far,[rng.randint(-3200,3200) for j in range(320)],'g711_independent' if i in [0,6] else False)
assert m.call('air_echo_reset_g711')==0
for i in range(50):
    far=[rng.randint(-8000,8000) for j in range(320)]
    block(far,[x//3 for x in far],{0:'g711_locking',1:'g711_tracking',30:'g711_converged',49:'g711_converged2'}.get(i))
assert not m.call('air_echo_faults')
m.call('air_echo_close')
u.hook_del(cb)
