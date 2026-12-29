"""No actual mic, no network. Run the production ARM path on artificial
voiced + unvoiced, bandwidth-limited echoes. Includes the first 400 ms,
loudspeaker compression, early/late reflections, overlap and silence."""
from duplex_routes import m,u,sym,lease,api,capture,io,clock,w,report
from arm_echo import digest,energy
from math import pi,sin,cos,log10,sqrt
from random import Random
from struct import Struct
import sys
assert __debug__
pack=Struct('<320h')
N=320
def source(seed,n,peak):
    rnd=Random(seed);p=0.0;x=y=0.0;data=[]
    for i in range(n):
        # Voiced buzz with changing pitch, fricative noise, syllable gaps.
        t=i/16000
        p+=(146+seed%91+32*sin(t*13+seed)+27*sin(t*7))*2*pi/16000
        env=max(0.0, .52+.47*sin(t*31+seed)+.19*sin(t*64+seed))
        x=.63*x+.37*rnd.uniform(-1,1)
        y=.89*y+.11*x
        voice=(.43*sin(p)+.28*sin(3*p)+.16*sin(5*p)+.09*sin(9*p))
        v=voice+(x-y)*(.6+.45*sin(15*t))
        data.append(round(min(1,max(-1,v))*env*peak))
    return data
def run(lag,coupling,crush,near_peak,seed,first=80):
    rnd=Random(seed);count=175
    n=N*count
    ref=source(seed,n,12000)
    speech=source(seed+53,n,near_peak)
    ref[135*N:]=[0]*(40*N)
    near=[x if first*N<=i<(first+40)*N or i>=155*N else 0 for i,x in enumerate(speech)]
    room=[];mic=[];lp=dc=0
    for i,r in enumerate(ref):
        lp=.65*lp+.35*max(-crush,min(crush,r))
        dc=.94*dc+.06*lp
        room.append(lp-dc)
        x=sum(room[i-lag-k]*a for k,a in ((0,1),(39,.31),(156,-.23),(583,.13),(1001,.08),(1593,-.066),(2221,.03))if i>=lag+k)
        mic.append(round(coupling*x+near[i]+rnd.randint(-24,24)+12))
    pos=[0]
    def pair(inp,dac,stamp,*_):
        p=pos[0]
        u.mem_write(inp,pack.pack(*mic[p:p+N]))
        u.mem_write(dac,pack.pack(*ref[p:p+N]))
        w(stamp,clock[0]);pos[0]+=N
    io['xt_pcm_read_pair']=pair
    report.clear()
    assert api('acquire',1,lease)==0
    assert api('prepare_session',lease,8,8)==0
    out=[]
    for frame in range(count):out.extend(pack.unpack(capture('record_20ms')))
    assert api('stop',lease)==api('release',lease)==0
    assert report['live.aec.errors']==report['live.aec.resets']==0
    def ratio(i,j):
        p=slice(i*N,j*N)
        return round(10*log10(max(1,energy(mic[p]))/max(1,energy(out[p]))),1)
    def strength(i,j):
        p=slice(i*N,j*N)
        return round(sum(x*y for x,y in zip(out[p],near[p]))/max(1,energy(near[p])),3)
    def leakage(i,j):
        return sum(1 for f in range(i,j) if sum(abs(x)for x in out[f*N:(f+1)*N])>55*N)
    onset=next((20*(k-first) for k in range(first,first+40) if abs(strength(k,k+1))>.28 and leakage(k,k+1)),800)
    early=leakage(0,first)
    late=leakage(first+43,150)
    # The dry segment contains microphone noise and DC in addition
    # to speech. Require bit-exact dry passthrough of the actual ADC.
    assert out[155*N:]==mic[155*N:], 'unexpected dry capture change'
    row=(lag,coupling,crush,near_peak,report['live.aec.offset'],ratio(0,min(20,first)),ratio(min(20,first//2),first),early,strength(first,first+40),int(out[155*N:]==mic[155*N:]),onset,late)
    if '--baseline' not in sys.argv:
        assert report['live.aec.ai_near']+report['live.aec.ai_suppressed']==report['live.aec.ai_far']+report['live.aec.ai_tail']
        assert report['live.aec.ai_opens']>0
    print('lag, coupling, clip, speech, align, startup/steady dB, above 55 before, overlap gain, exact dry ADC, onset ms, above 55 after',row,{k:v for k,v in report.items() if k.startswith('live.aec.ai')},flush=True)
    return row
if __name__=='__main__':
    print('AIR duplex acoustic stress',digest)
    cases=[(359,.065,15000,3100),(399,.16,5400,4300),(29,-.24,6800,3400),(386,.08,4700,1900),(742,.35,7600,6400)]
    rows=[run(*v,seed=77+i)for i,v in enumerate(cases)]
    extra=[run(359,.08,6000,3000,99,12),run(402,.12,5600,2900,92,36),run(421,.05,9000,1400,321,48)]
    if '--baseline' not in sys.argv:
        assert all(r[9]==1 and .68<=r[8]<=1.28 and r[7]<=2 and r[10]<=180 and r[11]<=2 for r in rows+extra),rows+extra
        print('AI synthetic speaker-only, overlapping speech and quiet recovery passed',flush=True)
