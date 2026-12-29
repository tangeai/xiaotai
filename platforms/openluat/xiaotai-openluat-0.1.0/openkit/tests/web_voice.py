"""Test the ARM VIEW capture route with controlled inputs, never open a device."""
from duplex_routes import m,u,sym,w,clock,lease,io,api,capture,report
from arm_echo import digest,energy
from wx_overlap import alaw,db,rms,pcm
from duplex_signals import dot,band
from random import Random
from math import sin,pi,sqrt
import sys, json
assert __debug__
reference='--previous' in sys.argv
ZERO=[0]*320
def run(kind,seq,sp=8,mic=8):
    at=[0]
    def paired(inp,dac,ts,*a):
        data,play=seq[at[0]]
        at[0]+=1
        u.mem_write(inp,pcm.pack(*data));u.mem_write(dac,pcm.pack(*play));w(ts,clock[0])
    io['xt_pcm_read_pair']=paired
    w(sym['air_reporting_video'],1)
    report.clear()
    assert not api('acquire',kind,lease)
    assert not api('prepare_session',lease,sp,mic)
    assert not api('set_av_focus',lease,0)
    samples=[]
    for _ in seq:
        samples.extend(pcm.unpack(capture('record_wechat_20ms' if kind==2 else 'record_20ms')))
    assert not api('stop',lease) and not api('release',lease)
    assert at[0]==len(seq)
    assert report['live.aec.errors']==0
    assert report['live.aec.frames']==(len(seq) if sp and mic else 0)
    if kind==4:
        assert not any(k.startswith('live.wxmic.') for k in report)
        if not reference:
            assert report['live.webmic.blocks']==(len(seq) if mic else 0)
            assert report['live.webmic.clipped']==0
            assert report['live.webmic.out_peak']==max(map(abs,samples))<=24000
    else:
        assert not any(k.startswith('live.webmic.') for k in report)
    return samples
def tone(amp):
    return [round(amp*(.76*sin(2*pi*400*i/16000)+.24*sin(2*pi*850*i/16000))) for i in range(320)]
def matched(amp,sp=8,mic=8):
    seq=[(tone(amp),ZERO)]*18
    web=run(4,seq,sp,mic)
    wx=run(2,seq,sp,mic)
    if not reference:assert wx==web,('WEB/WX',amp,sp,mic)
    data=alaw(web[-320*10:])
    before=alaw(tone(amp)*10)
    print('level',amp,'speaker',sp,'mic',mic,'inRMS',round(rms(before),2),
          'A-law RMS',round(rms(data),2),'dB',db(rms(data),rms(before)),
          'peak',max(map(abs,web)),flush=True)
    if not mic or not amp:assert not any(web)
    if not reference and mic==8:
        if 140<=amp<=900:assert db(rms(data),rms(before))>10
        if amp<=15:assert rms(data)<=20
        if amp>=28000:assert max(map(abs,web))<=24000
    return round(rms(data),2)
print('ARM VIEW G711',digest, 'reference',reference,flush=True)
levels=[matched(a) for a in (0,12,140,450,900,3600,12500,32000)]
matched(900,0,8)
matched(900,8,0)
# Re-open after a completely disabled mic and after a loud burst.
assert matched(450)==levels[3]
assert matched(32000)==levels[-1] and matched(450)==levels[3]
# Remote playback, synthetic echo and an independent local talker.
for delay,seed in ((192,853),(392,302)):
    sr=Random(seed)
    N=159*320
    near=band(sr,36*320,1000)
    talk=near+[0]*(71*320)+near+[0]*(16*320)
    far=[0]*(37*320)+band(sr,122*320,9400)
    assert len(talk)==len(far)==N
    data=[x+round(.12*far[i-delay] if i>=delay else 0) for i,x in enumerate(talk)]
    seq=[(data[j:j+320],far[j:j+320]) for j in range(0,N,320)]
    web=run(4,seq)
    if not reference:assert web==run(2,seq)
    remote=alaw(web)
    dry=remote[7*160:35*160];mixed=remote[114*160:142*160]
    voice=alaw(near)[7*160:35*160]
    alone=remote[87*160:106*160]
    corr=dot(mixed,voice)/sqrt(max(1,energy(mixed)*energy(voice)))
    change=db(dot(mixed,voice),dot(dry,voice))
    print('paired',delay,'dB',change,'correlation',round(corr,3),'far RMS',round(rms(alone),2),flush=True)
    if not reference:
        assert abs(change)<3 and corr>.80 and rms(alone)<75
print('VIEW routing, reentry, A-law and paired speech complete',json.dumps(levels),flush=True)
