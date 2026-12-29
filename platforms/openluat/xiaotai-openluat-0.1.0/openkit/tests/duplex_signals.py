"""Deterministic ARM-only two-source acoustics probes. No captured speech.
The DAC and microphone are synchronous at 16 kHz. A dispersive FIR and
uncorrelated sources model a room, overlapping talk, a long pause and tail."""
import math,random
from arm_echo import m,u,sym,digest,sample,energy
assert __debug__
N=320
def band(r,n,amp):
    # Two independent shaped-noise sources, amplitude envelopes and pauses.
    lo=hi=0.0
    out=[]
    for i in range(n):
        hi=hi*.42+.58*r.uniform(-amp,amp)
        lo=lo*.94+.06*hi
        env=.65+.32*math.cos((i//N)*.33)
        out.append(round((hi-lo)*env))
    return out
def dot(x,y):return sum(i*j for i,j in zip(x,y))
def run(lag,sign,seed):
    assert m.call('air_echo_reset')==0
    rnd=random.Random(seed)
    n=160*N
    base=band(rnd,n,12300)
    ref=base[:132*N]+[0]*(28*N)
    def delayed(i):
        return ref[i] if i>=0 else 0
    taps=[(0,.45),(26,.099),(119,-.067),(454,.036)]
    echo=[round(sign*sum(g*delayed(i-lag-k) for k,g in taps)) for i in range(n)]
    noise=[rnd.randint(-22,22) for i in range(n)]
    near=band(rnd,n,7500)
    mic=[v+noise[i]+(near[i] if 95*N<=i<124*N else 0)for i,v in enumerate(echo)]
    out=[]
    for i in range(0,n,N):
        out+=sample(mic[i:i+N],ref[i:i+N])
    assert not m.call('air_echo_faults')
    solo=slice(65*N,95*N)
    both=slice(100*N,124*N)
    erle=10*math.log10(energy(mic[solo])/max(1,energy(out[solo])))
    gain=dot(near[both],out[both])/energy(near[both])
    after=out[-10*N:]==mic[-10*N:]
    result=(lag,sign,m.call('air_echo_delay'),round(erle,2),round(gain,3),after)
    print('ARM dispersion lag sign offset ERLE(dB) near gain dry bypass',*result)
    m.call('air_echo_close')
    assert m.call('air_echo_bytes')==0
    return result
if __name__=='__main__':
    print(digest)
    cases=[(0,1),(223,-1),(746,1),(1250,-1)]
    results=[run(d,s,739+i) for i,(d,s) in enumerate(cases)]
    assert all(erle>=12 and .72<=gain<=1.28 and dry for _,_,_,erle,gain,dry in results),results
