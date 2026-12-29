"""Exercise actual ES8311 capture frontend for different owners and levels.
Covers the near/far interaction with WeChat's post-AEC digital leveler.
Does not write PCM, connect to a server, or touch any device.
"""
from duplex_routes import m,u,sym,lease,api,capture,io,clock,w,report
from duplex_signals import band,dot
from arm_echo import digest,energy
from math import log10,sqrt
from random import Random
from struct import Struct
assert __debug__
shape=Struct('<320h')
def run(owner,video,lag,near_amp,coupling):
    rng=Random(317)
    nr=160
    n=nr*320
    ref=band(rng,n,11000)
    near=band(rng,n,near_amp)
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
    train=slice(20*320,45*320)
    far=slice(70*320,105*320)
    both=slice(122*320,160*320)
    def erle(seg):return round(10*log10(energy(echo[seg])/max(1,energy(out[seg]))),2)
    gain=dot(near[both],out[both])/energy(near[both])
    peak=max(map(abs,out))
    shape_corr=dot(near[both],out[both])/sqrt(max(1,energy(near[both])*energy(out[both])))
    result=(owner,video,lag,near_amp,coupling,erle(train),erle(far),round(gain,3),round(shape_corr,3),peak)
    print('role video lag amp coupling early_dB steady_dB near_gain correlation peak',*result,flush=True)
    return result
print('ARM after AEC and uplink levels',digest)
cases=[(1,False,115,1800,.37),(2,False,115,1800,.37),(2,True,115,1800,.37),
       (2,True,513,650,.11),(2,True,732,6000,.55),(3,True,115,1800,.37),
       (3,False,115,1800,.37),(4,False,115,1800,.37),(5,False,115,1800,.37)]
rows=[run(*args) for args in cases]
assert all(row[5]>=12 and row[6]>=12 and row[7]>.72 and row[8]>.80 and row[9]<=24000 for row in rows),rows
assert rows[1][5:]==rows[2][5:],rows
assert rows[1][7]>=4 and rows[3][7]>=6,rows
print('ARM post-AEC levels validated. Speech retained with concurrent playback in all nine cases.')
