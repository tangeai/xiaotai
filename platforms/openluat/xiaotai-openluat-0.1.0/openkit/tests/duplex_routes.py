"""Execute the linked ARM ownership, codec control and AEC frontend.
Only the board/service boundary is stubbed. No network, disk PCM or USB.
"""
from arm_echo import m,u,sym,digest
from native_test import (UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3,
    UC_ARM_REG_PC,UC_ARM_REG_LR,UC_HOOK_CODE)
import struct, random
assert __debug__
def w(p,n):u.mem_write(p,struct.pack('<I',n&0xffffffff))
def rd(p):return struct.unpack('<I',u.mem_read(p,4))[0]
def hook(pc,cb):
    def wrapped(cpu,at,size,extra):
        val=cb(*(cpu.reg_read(r) for r in (UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3)))
        cpu.reg_write(UC_ARM_REG_R0,(val or 0)&0xffffffff)
        cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    return u.hook_add(UC_HOOK_CODE,wrapped,begin=pc&~1,end=pc&~1)
def yes(*_):return 0
p=0x20031000
def provide(table,slot,fn):
    a=table+0x100+4*slot
    u.mem_write(a,b'\x70\x47')
    hook(a,fn);w(table+4*slot,a|1)
clock=[1000]
report={}
def log(key,val,*_):
    s=bytes(u.mem_read(key,64)).split(b'\0')[0].decode()
    report[s]=val
def wait(ms,*_):clock[0]+=ms
w(sym['xt'],p)
provide(p,2,log);provide(p,3,wait);provide(p,4,lambda *_:clock[0])
w(p+9*4,p+0x200)
for i in (2,3,4,11):provide(p+0x200,i,yes)
io={}
def bridge(key):
    return lambda *args:io.get(key,yes)(*args)
for k in ('vPortEnterCritical','vPortExitCritical','xt_pcm_drain_input','xt_pcm_seal','xt_pcm_flush','xt_pcm_gain','xt_pcm_push'):
    hook(sym[k],bridge(k))
io['xt_pcm_state']=lambda buf,*_:u.mem_write(buf,bytes(28))
hook(sym['xt_pcm_state'],bridge('xt_pcm_state'))
io['liot_rtos_task_sleep_ms']=wait
hook(sym['liot_rtos_task_sleep_ms'],bridge('liot_rtos_task_sleep_ms'))
pcm,lease,time,old,second=0x0c600000,0x0c600400,0x0c600500,0x0c600600,0x0c600700
rng=random.Random(195)
raw=struct.pack('<320h',*(rng.randint(-2900,2900)for _ in range(320)))
far=struct.pack('<320h',*(rng.randint(-8000,8000)for _ in range(320)))
def paired(mic,dac,at,*_):
    if fault[0]:return fault[0]
    u.mem_write(mic,raw);u.mem_write(dac,far)
    w(at,clock[0]);return 0
fault=[0]
io['xt_pcm_read_pair']=paired
hook(sym['xt_pcm_read_pair'],bridge('xt_pcm_read_pair'))
def count(pc):
    n=[0]
    def observer(*_):n[0]+=1
    u.hook_add(UC_HOOK_CODE,observer,begin=pc&~1,end=pc&~1)
    return n
calls=count(sym['speex_echo_cancellation'])
gains=count(sym['wx_voice_process'])
def api(op,*args):return m.call('demo_ai_audio_'+op,*args)
def capture(op,d=20):
    clock[0]+=d
    rc=api(op,lease,pcm,time)
    assert rc==0,rc
    if op!='record_20ms':assert rd(time)==clock[0]
    return bytes(u.mem_read(pcm,640))
def session(kind,op,focus,label):
    report.clear()
    assert api('acquire',kind,lease)==0
    assert api('acquire',kind,second)!=0
    assert api('prepare_session',lease,8,8)==0
    assert api('set_av_focus',lease,focus)==0
    assert api('is_ready',lease)==1 and api('release',lease)!=0
    assert report['live.aec.speex']==(kind!=6)
    assert 0<m.call('air_echo_bytes')<=68*1024 if kind!=6 else m.call('air_echo_bytes')==0
    assert api('record_20ms',old,pcm)!=0
    if kind!=6:
        u.mem_write(pcm,far)
        assert api('play',lease,pcm,320)==0
    before,initial=calls[0],gains[0]
    for _ in range(3):
        out=capture(op)
        if kind==6:assert out==raw
    assert calls[0]-before==(3 if kind!=6 else 0)
    assert gains[0]-initial==(3 if kind in (2,4) else 0)
    assert api('set_levels',lease,8,0)==0
    assert capture(op)==bytes(640)
    assert api('set_levels',lease,0,8)==0
    out=capture(op)
    if kind not in (2,4):assert out==raw
    else:assert out!=raw and any(out)
    assert calls[0]-before==(3 if kind!=6 else 0)
    assert api('set_levels',lease,8,8)==0
    capture(op)
    capture(op,80)
    assert calls[0]-before==(5 if kind!=6 else 0)
    fault[0]=7
    assert api(op,lease,pcm,time)!=0 and not any(u.mem_read(pcm,640))
    fault[0]=0
    assert api('stop',lease)==0
    if kind==4:
        assert report['live.webmic.blocks']==6 and report['live.webmic.clipped']==0
        assert 'live.wxmic.blocks' not in report
    else:assert 'live.webmic.blocks' not in report
    if kind!=6:
        expected={'owner':kind,'paired':5,'frames':5,'errors':0,'resets':2}
        for k,v in expected.items():assert report['live.aec.'+k]==v,(label,k,report)
    else:assert 'live.aec.frames' not in report
    u.mem_write(old,bytes(u.mem_read(lease,8)))
    assert api('release',lease)==0
    assert m.call('air_echo_bytes')==0 and not api('is_ready',old)
    print('ARM route',label,'DSP blocks',calls[0]-before,'OK')
if __name__=='__main__':
    print('media ELF',digest)
    for i in range(2):
        for kind,op,focus,label in [(1,'record_20ms',0,'AI'),(2,'record_wechat_20ms',0,'WeChat audio'),
                (2,'record_wechat_20ms',1,'WeChat video'),(3,'record_20ms',0,'device audio'),
                (3,'record_device_video_20ms',1,'device video'),(4,'record_20ms',0,'live'),
                (5,'record_20ms',0,'group PTT'),(6,'record_20ms',0,'recorder bypass')]:
            session(kind,op,focus,label)
    assert calls[0]==70
    print('ARM 16 lifecycle cases, single AEC per paired block, muted, stale lease & no cross-session state OK')
