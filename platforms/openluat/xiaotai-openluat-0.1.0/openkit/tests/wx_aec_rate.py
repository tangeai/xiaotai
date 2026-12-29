"""Exercise actual ES8311 capture frontend for different owners and levels.
Covers the near/far interaction with WeChat's post-AEC digital leveler.
Does not write PCM, connect to a server, or touch any device.
"""
from duplex_routes import m,u,sym,lease,api,capture,io,clock,w,report
from duplex_signals import band,dot
from arm_echo import digest,energy
from math import log10,sqrt
import sys
from random import Random
from struct import Struct
assert __debug__
shape=Struct('<320h')
def run(owner,video,lag,near_amp,coupling,active):
    w(sym["air_reporting_video"],int(active))
    rng=Random(317)
    nr=160
    n=nr*320
    ref=band(rng,n,11000)
    near=band(rng,n,near_amp)
    # The far signal deliberately extends beyond the uplink passband to
    # stress alias rejection. Limit the independent near source to voice
    # frequencies before measuring correlation, at the same RMS level.
    dry=[0,0]+near+[0,0]
    smooth=[sum(a*v for a,v in zip((1,4,6,4,1),dry[i:i+5])) for i in range(n)]
    norm=sqrt(energy(near)/energy(smooth))
    near=[round(v*norm)for v in smooth]
    echo=[round((ref[i-lag]*coupling if i>=lag else 0)+(ref[i-lag-31]*coupling*.27 if i>=lag+31 else 0)) for i in range(n)]
    mic=[round(y+rng.randint(-12,12)+(near[i]if i>=110*320 else 0)) for i,y in enumerate(echo)]
    offset=[0]
    def pair(inp,dac,stamp,*_):
        p=offset[0]
        u.mem_write(inp,shape.pack(*mic[p:p+320]))
        u.mem_write(dac,shape.pack(*ref[p:p+320]))
        w(stamp,clock[0]);offset[0]+=320
    io['xt_pcm_read_pair']=pair
    report.clear()
    assert api('acquire',owner,lease)==0
    assert api('prepare_session',lease,8,8)==0
    assert api('set_av_focus',lease,int(video))==0
    op='record_wechat_20ms' if owner==2 else ('record_device_video_20ms' if owner==3 and video else 'record_20ms')
    out=[]
    for frame in range(nr):out.extend(shape.unpack(capture(op)))
    assert api('stop',lease)==api('release',lease)==0
    assert report['live.aec.frames']==report['live.aec.paired']==nr and not report['live.aec.errors'] and not report['live.aec.resets']
    assert report['live.aec.g711']==(nr if active and video else 0),report
    assert all(-24000<=v<=24000 for v in out)
    # Exactly the two-point averaging used by calls_audio.c, followed by the
    # actual A-law sender's signal domain. Measure the 8 kHz samples.
    def g(x):return [int((a+b)/2) for a,b in zip(x[::2],x[1::2])]
    out,near,echo=map(g,(out,near,echo))
    if active:
        # The two common FIR paths add exactly 12 narrowband samples.
        # Compensate only that documented, fixed delay for gain/correlation.
        near=[0]*12+near[:-12]
        echo=[0]*12+echo[:-12]
    train=slice(20*160,45*160)
    far=slice(70*160,105*160)
    both=slice(122*160,160*160)
    def erle(seg):return round(10*log10(energy(echo[seg])/max(1,energy(out[seg]))),2)
    gain=dot(near[both],out[both])/energy(near[both])
    peak=max(map(abs,out))
    shape_corr=dot(near[both],out[both])/sqrt(max(1,energy(near[both])*energy(out[both])))
    result=(owner,video,lag,near_amp,coupling,erle(train),erle(far),round(gain,3),round(shape_corr,3),peak)
    print('8k G711 input',str(active),*result,flush=True)
    return result
print('WeChat AV comparison at 8 kHz, after capture AEC and software leveler',digest,flush=True)
samples=[(115,1800,.37),(513,650,.11),(732,6000,.55),(359,2200,.08)]
for case in samples:
    base=run(2,True,*case,False)
    av=run(2,True,*case,True)
    assert min(av[5:7])>=12 and av[6]>=base[6]-5 and av[8]>=.87,(base,av)
    assert .80 < av[7]/base[7] < 1.23 and av[9]<=24000,(base,av)
print('G711 bounds completed',flush=True)
