"""Replay the Air 0.7.0 capture ring, without a device. Known DMA samples only.
This verifies an explanation consistent with the 0.8.7 counters. It cannot
time individual overflows in an already completed hardware run."""
import sys,struct,hashlib,io
from pathlib import Path
assert __debug__
fw=Path(sys.argv[1]); ver=sys.argv[2]
sys.path[:0]=[str(fw/'test-env'),str(fw.parent/'customer/tools')]
from native_test import (Machine,ELFFile,UC_HOOK_CODE,UC_ARM_REG_R0,
    UC_ARM_REG_R1,UC_ARM_REG_PC,UC_ARM_REG_LR)
from images import pkg_read
b=fw/'dist/base'
package=(b/'airbase.binpkg').read_bytes()
assert hashlib.sha256(package).hexdigest()=='379e541704b686480da5cd038f5b94a629ef9d2f667345b3bade2ed663369639'
elf=(b/'debug/airbase.elf').read_bytes()
m=Machine(elf,pkg_read(package)['AP'])
u=m.u
a={}; owner=None
for s in ELFFile(io.BytesIO(elf)).get_section_by_name('.symtab').iter_symbols():
    if s['st_info']['type']=='STT_FILE':owner=s.name.replace(chr(92),'/').split('/')[-1]
    if owner=='audio.c':a[s.name]=int(s['st_value'])
m.syms['xt_test_i2s_rx']=a['samples_cb']
stamp=0
def stub(name,time=False):
    def h(cpu,addr,size,unused):
        cpu.reg_write(UC_ARM_REG_R0,stamp if time else 0)
        cpu.reg_write(UC_ARM_REG_R1,0)
        cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    p=m.syms[name]&~1
    u.hook_add(UC_HOOK_CODE,h,begin=p,end=p)
for s in ('luat_rtos_entry_critical','luat_rtos_exit_critical','luat_mcu_tick64_ms'):stub(s,s=='luat_mcu_tick64_ms')
def write(k,n):u.mem_write(a[k],struct.pack('<I',n))
def read(k):return struct.unpack('<I',u.mem_read(a[k],4))[0]
write('active',1)
for k in ('dma','produced','consumed','overruns','closing','sealed'):write(k,0)
src=0x0c170000;dst=src+1024;far=dst+1024;at=far+1024;stats=at+20
def push(event,i):
    global stamp
    stamp=20*i
    contents=struct.pack('<h',i)*320
    u.mem_write(src,contents)
    assert m.call('xt_test_i2s_rx',0,event,src,640)==0
    return contents
for event in range(8):
    push(event,1)
    if read('produced'):break
else:raise AssertionError('Missing RX callback')
assert m.call('xt_pcm_drain_input')==1
def numbers():
    m.call('xt_pcm_state',stats)
    return struct.unpack('<7I',u.mem_read(stats,28))
start=numbers()[0]
for i in range(609):push(event,i+1)
assert read('produced')-read('consumed')==128
assert numbers()[6]==481
assert m.call('xt_pcm_drain_input')==128
assert m.call('xt_pcm_read_pair',dst,far,at)==1
for i in range(610,2378):
    block=push(event,i)
    assert m.call('xt_pcm_read_pair',dst,far,at)==0
    assert bytes(u.mem_read(dst,640))==block and bytes(u.mem_read(far,640))==bytes(640)
    assert struct.unpack('<I',u.mem_read(at,4))[0]==stamp
assert numbers()[0]-start==2377 and numbers()[6]==481
assert m.call('xt_pcm_drain_input')==0
print('PASS actual ARM ring: 609 inactive blocks, 128 discarded on enable, 481 overflows before enable, 1768 unique enabled blocks in order. No old samples after drain.')
