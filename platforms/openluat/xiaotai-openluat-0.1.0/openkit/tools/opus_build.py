"""Use the same fixed point mono Opus 1.4 source as the HM release.
No F9 archive, FPU, assembly or compiler-dependent CPU dispatch."""
import re,hashlib,subprocess,concurrent.futures
from pathlib import Path
from arm import Arm,ROOT,CFLAGS
def build(arm,cache):
    p=ROOT/'product/opus'
    files=[]
    for stem in ('celt','opus','silk'):
        txt=(p/(stem+'_sources.mk')).read_text().replace('\\\n',' ')
        for group in [stem.upper()+'_SOURCES']+(['SILK_SOURCES_FIXED'] if stem=='silk' else []):
            line=re.search('^'+group+r'\s*=\s*([^\n]+)',txt,re.M).group(1)
            files+=[p/f for f in line.split() if f.endswith('.c')]
    flags=CFLAGS+['-O2','-DOPUS_BUILD','-DFIXED_POINT','-DDISABLE_FLOAT_API','-DVAR_ARRAYS','-DHAVE_LRINTF=0',
                  '-fno-math-errno','-fno-strict-aliasing','-fno-asynchronous-unwind-tables','-fno-unwind-tables',
                  '-DOPUS_VERSION="1.4"']
    flags+=['-I'+str(p/i) for i in ['include','celt','silk','silk/fixed','src']]
    h=hashlib.sha256(str((str(arm.bin),flags)).encode())
    for f in files+sorted(p.rglob('*.h')):h.update(f.read_bytes())
    cache.mkdir(exist_ok=True,parents=True)
    lib=cache/('opus-'+h.hexdigest()[:16]+'.a')
    if lib.exists():return lib
    def compile(pair):
        i,f=pair;o=cache/('opus%03d.o'%i)
        arm('gcc',*flags,'-c',f,'-o',o)
        return o
    with concurrent.futures.ThreadPoolExecutor(max_workers=7) as pool:
        objs=list(pool.map(compile,enumerate(files)))
    rsp=cache/'opus.rsp';rsp.write_text('\n'.join('"'+f.as_posix()+'"' for f in objs),encoding='utf8')
    tmp=lib.with_suffix('.tmp')
    if tmp.exists():tmp.unlink()
    arm('ar','rcs',tmp,'@'+str(rsp))
    tmp.replace(lib)
    return lib
if __name__=='__main__':
    import sys
    print(build(Arm(Path(sys.argv[1])),Path(sys.argv[2])))
