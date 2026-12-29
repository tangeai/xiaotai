"""Run the actual customer ELF, no native calls to a real device."""
import io,sys,struct,json,random,math,hashlib
from pathlib import Path
fw=Path(sys.argv[1]).resolve();ver=sys.argv[2]
sys.path[:0]=[str(fw/'test-env'),str(fw.parent/'customer/tools')]
from native_test import Machine,ELFFile
from images import pkg_read,check_app,HEAD,APP_XIP
a=fw/'dist'/ver;b=fw/'dist/base'
image=(a/'xiaotai-app.bin').read_bytes()
api=json.loads((b/'runtime-api.json').read_bytes())
digest=hashlib.sha256(image).hexdigest()
assert digest==json.loads((a/'app.json').read_bytes())['sha256']
check_app(image,api)
m=Machine((b/'debug/airbase.elf').read_bytes(),pkg_read((b/'airbase.binpkg').read_bytes())['AP'])
u=m.u;elf=ELFFile(io.BytesIO((a/'xiaotai.elf').read_bytes()))
sym={s.name:int(s['st_value']) for s in elf.get_section_by_name('.symtab').iter_symbols() if s.name}
m.syms.update(sym)
u.mem_write(APP_XIP,image)
lma,ds,bo,bs=HEAD.unpack_from(image)[7:11]
u.mem_write(api['ram'],image[64+lma:64+lma+ds]);u.mem_write(api['ram']+bo,bytes(bs))
def sample(mic,ref):
    p=0x0c600000
    u.mem_write(p,struct.pack('<320h',*mic));u.mem_write(p+1024,struct.pack('<320h',*ref))
    m.call('air_echo_apply',p,p+1024)
    return list(struct.unpack('<320h',u.mem_read(p,640)))
def energy(data):return sum(x*x for x in data)
if __name__=='__main__':
    print(digest,m.call('air_echo_reset'),m.call('air_echo_bytes'),m.call('air_echo_faults'))
    assert m.call('air_echo_bytes')>24000
    n=320*120
    for d in [24,223,746,1250]:
        m.call('air_echo_reset')
        r=random.Random(718)
        far=[r.randint(-10000,10000)for _ in range(n)]
        echo=[(far[i-d]//2 if i>=d else 0)+(far[i-d-29]//6 if i>=d+29 else 0) for i in range(n)]
        filtered=[]
        for i in range(0,n,320):
            filtered+=sample(echo[i:i+320],far[i:i+320])
        print('delay',d,'ERLE',[(j,round(10*math.log10(energy(echo[320*(j-10):320*j])/max(1,energy(filtered[320*(j-10):320*j]))),2))for j in [20,35,55,75,100,120]],'errors',m.call('air_echo_faults'))
    import echo_replay
    echo_replay.check(m,sym)
