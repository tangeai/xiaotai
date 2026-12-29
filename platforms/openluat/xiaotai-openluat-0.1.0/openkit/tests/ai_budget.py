"""Thumb block count, same artificial mic, reference, mixed and dry inputs
through the complete recording stage in either ELF. No on-device load claim."""
from duplex_routes import api,capture,io,clock,lease,report,w,m,u,sym
from arm_echo import digest
from unicorn import UC_HOOK_BLOCK
from collections import Counter
from struct import Struct
from random import Random
from sys import argv
assert __debug__
fmt=Struct('<320h')
rng=Random(824)
measures={}
visits=Counter()
def count(cpu,address,n,ctx):visits[(address,n)]+=1
def estimate():
    instructions=0
    for (address,n),hits in visits.items():
        if not 1<=n<=2048:continue
        block=u.mem_read(address,n)
        pos=0
        while pos<n-1:
            instructions+=hits
            pos+=4 if block[pos+1]>>3>=29 else 2
    return instructions
def pair(a,b,c,*_):
    u.mem_write(a,mic);u.mem_write(b,dac);w(c,clock[0])
io['xt_pcm_read_pair']=pair
assert api('acquire',1,lease)==0 and api('prepare_session',lease,10,8)==0
print('AI full capture ARM path',digest,flush=True)
prev=[0]*370
for tick in range(121):
    vals=[rng.randint(-7600,7600) for _ in range(320)] if 1<=tick<=91 else [0]*320
    spoken=[rng.randint(-2200,2200) if 65<=tick<83 else 0 for _ in range(320)]
    mic=fmt.pack(*(v//12+other for v,other in zip(prev[:320],spoken)))
    prev=prev[320:]+vals
    dac=fmt.pack(*vals)
    tag={0:'dry',1:'search',2:'align',4:'settling',56:'speaker',67:'overlap',78:'overlap2',99:'tail',120:'quiet'}.get(tick)
    if tag:
        visits.clear();h=u.hook_add(UC_HOOK_BLOCK,count);u.ctl_flush_tb()
    out=capture('record_20ms')
    if tag:
        u.hook_del(h);u.ctl_flush_tb();measures[tag]=estimate();assert measures[tag]>10000
        print('capture',tag,measures[tag],'instructions',flush=True)
assert api('stop',lease)==api('release',lease)==0
assert report['live.aec.frames']==121 and report['live.aec.errors']==report['live.aec.over20']==0
print('filter memory',report['live.aec.bytes'],'bytes')
if '--baseline' not in argv:
    assert max(measures[k] for k in ('speaker','overlap','overlap2','tail'))<870000,measures
    assert report['live.aec.bytes']<40000
