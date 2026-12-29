"""Deterministic ARM tests for aligned far-end and near-end PCM. No I/O."""
def check(m,sym):
    import struct,random,math
    u=m.u
    p=0x0c600000
    def run(mic,ref):
        u.mem_write(p,struct.pack('<320h',*mic))
        u.mem_write(p+1024,struct.pack('<320h',*ref))
        m.call('air_echo_apply',p,p+1024)
        return struct.unpack('<320h',u.mem_read(p,640))
    rng=random.Random(718)
    def audio(n,gain):return [rng.randint(-gain,gain) for _ in range(n)]
    def energy(x):return sum(i*i for i in x)
    m.call('air_echo_reset')
    dry=audio(320,10000)
    assert list(run(dry,[0]*320))==dry
    reports=[]
    for delay in (24,223,746):
        m.call('air_echo_reset')
        n=320*55
        far=audio(n,10000)
        echo=[(far[i-delay]//2 if i>=delay else 0)+(far[i-delay-29]//6 if i>=delay+29 else 0)for i in range(n)]
        after=[]
        for i in range(0,n,320):
            after.extend(run(echo[i:i+320],far[i:i+320]))
        db=10*math.log10(energy(echo[-3200:])/max(energy(after[-3200:]),1))
        near=audio(320,9000)
        both=run(near,audio(320,6000))
        # Double talk must retain near-end speech. This is a correlated energy
        # check, not a measured loudspeaker or real-world performance claim.
        ratio=sum(a*b for a,b in zip(near,both))/energy(near)
        reports.append((delay,round(db,2),round(ratio,2)))
        assert db>=12 and .72<ratio<1.28, reports
    print('ARM synthetic echo (delay samples, ERLE dB, near gain)',reports,flush=True)
    m.call('air_echo_reset')
    def boost(data,far=None,level=8):
        u.mem_write(p,struct.pack('<320h',*data))
        u.mem_write(p+1024,struct.pack('<320h',*(far or [0]*320)))
        m.call('wx_voice_process',p,p+1024,level)
        return struct.unpack('<320h',u.mem_read(p,640))
    m.call('wx_voice_reset')
    tone=lambda amplitude:[int(amplitude*math.sin(math.pi*i/16))for i in range(320)]
    assert not any(boost(tone(0)))
    for _ in range(12):
        assert max(map(abs,boost(audio(320,28))))<=48
    for _ in range(15):quiet=boost(tone(260))
    pk=max(map(abs,quiet))
    assert 2700<pk<6200,pk
    # Instant loud speech, signed extrema, soft speech during double talk,
    # silence and mute must never wrap samples or leak a preceding call.
    limit=max(map(abs,boost([-32768,32767]*160)))
    assert 20000<=limit<=24000
    for _ in range(10):both=boost(tone(440),tone(4000))
    assert 2.0 < sum(x*y for x,y in zip(both,tone(440)))/energy(tone(440))<13.0
    assert not any(boost(tone(9000),tone(9000),0))
    m.call('wx_voice_reset')
    weak=boost(tone(250),tone(1000))
    m.call('wx_voice_reset')
    assert weak==boost(tone(250),tone(1000))
    for _ in range(14):noise=boost(tone(60),tone(3000))
    assert max(map(abs,noise))<=215
    m.call('wx_voice_reset')
    assert not any(boost(tone(0)))
    print('WX ARM gain, double talk, quiet, mute, session reset and limiter OK',pk,limit,flush=True)
    return reports
