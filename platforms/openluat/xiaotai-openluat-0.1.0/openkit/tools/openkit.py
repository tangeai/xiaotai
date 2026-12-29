"""Build the standalone product, base or factory install. Never accesses serial ports."""
import argparse,hashlib,json,os,re,sys,subprocess,zipfile
from pathlib import Path
from extend_hal import ROOT,put,stage as stage_base,edit
from stage_app import stage as stage_product,sync
PARENT=ROOT.parent.parent
def require(ok,message):
    if not ok:raise ValueError(message)
def digest(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def env_setup(root):
    require(re.fullmatch(r'[A-Za-z]:[a-zA-Z0-9_./-]+',root.as_posix()),'Use a local ASCII build path')
    require(root.drive.upper()!='C:', 'Use D: or another data volume for builds')
    require(not root.is_relative_to(ROOT) and not ROOT.is_relative_to(root),'Keep build output outside source')
    if root.exists() and any(root.iterdir()) and not (root/'.air-openkit').is_file():
        raise ValueError('Use an empty or previously initialized OpenKit work path')
    root.mkdir(parents=True,exist_ok=True)
    (root/'.air-openkit').touch()
    tmp=root/'tmp';tmp.mkdir(exist_ok=True)
    os.environ.update({key:str(tmp) for key in ['TEMP','TMP','TMPDIR']})
    os.environ.update(PYTHONDONTWRITEBYTECODE='1',PYTHONPYCACHEPREFIX=str(root/'pycache'),PYTHONUTF8='1',
                      PIP_CACHE_DIR=str(root/'pip'),PIP_DISABLE_PIP_VERSION_CHECK='1',PIP_NO_CACHE_DIR='1',
                      XDG_CACHE_HOME=str(root/'cache'),XMAKE_GLOBALDIR=str(root/'xmakehome'))
def unpack(customer,cache):
    meta=json.loads((ROOT/'libraries.json').read_bytes())
    archive=cache/'openkit'/meta['archive']
    require(digest(archive)==meta['sha256'],'Libraries changed')
    product=customer/'product'
    with zipfile.ZipFile(archive) as z:
        for member in z.infolist():
            rel=Path(member.filename)
            require(not rel.is_absolute() and '..' not in rel.parts and not rel.drive and rel.parts[0] in ['lvgl','opus','json'],'Invalid member')
            p=product/rel
            data=z.read(member)
            if not p.is_file() or p.read_bytes()!=data:
                p.parent.mkdir(parents=True,exist_ok=True)
                p.write_bytes(data)
def populate(customer,hal=None):
    seed=ROOT/'seed'
    for name in ['dependencies.json','firmware/app.ld']:
        put(seed/name,customer/name)
    # Application staging has common headers, linker script and tools, no CSDK.
    for name in ['tools','platforms/common/include']:
        sync(seed/name,customer/name)
    for f in (ROOT/'board').glob('*.h'):
        put(f,customer/'platforms/common/include'/f.name)
    from extend_hal import panel_test
    panel_test(customer)
    edit(customer/'tools/native_test.py','56000000','360000000')
    edit(customer/'tools/native_test.py','(0x0c000000,0x200000)','(0x0c000000,0x800000)')
    if hal is not None:
        sync(seed,hal)
        stage_base(hal,customer)
def run(*args):
    subprocess.run([sys.executable,'-B','-u',*map(str,args)],check=True)
def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('task',choices=['base','app','update','all'])
    p.add_argument('--work',type=Path,required=True)
    p.add_argument('--base',type=Path,help='For app/update. Defaults to the delivered runtime')
    p.add_argument('--assets',type=Path,default=PARENT/'Air780Exx_V1.4_TiRTC')
    p.add_argument('--cache',type=Path,default=PARENT/'xiaotai-openluat-deps')
    p.add_argument('--mode',choices=['local','online','diagnostic','calltest'],default='online')
    p.add_argument('--version',required=True)
    p.add_argument('--old-orientation',action='store_true',help='Alternate panel mounting')
    a=p.parse_args()
    root=a.work.resolve()
    env_setup(root)
    require(re.fullmatch(r'\d+\.\d+\.\d+',a.version),'Version must be numeric')
    cache=a.cache.resolve();assets=a.assets.resolve()
    os.environ.update(AIR_MODE=a.mode,AIR_ROTATE_180='0' if a.old_orientation else '1')
    customer=root/'customer';work=root/'FW';hal=root/'hal'
    fresh=a.task in ('all','base')
    require(not(fresh and a.base),'A fresh base is built from source')
    populate(customer,hal if fresh else None)
    dist=work/'dist'
    base=dist/'base'
    paths=work/'paths.json'
    if not paths.exists():
        if fresh:run(hal/'tools/prepare.py','--work',work,'--cache',cache,'--assets',assets)
        else:run(customer/'tools/prepare_app.py','--work',work,'--assets',assets)
    tools=json.loads(paths.read_bytes())
    if fresh:require('tree' in tools,'Use an independent build path for the base')
    opts=['--work',work,'--version',a.version,'--cache',cache]
    if fresh and (Path(tools['tree'])/'sdk/.xmake').is_dir():opts.append('--resume')
    if fresh:
        run(hal/'tools/build.py','base',*opts)
        if a.task=='base':return
    else:
        runtime=a.base.resolve() if a.base else ROOT/'firmware/base'
        if runtime!=base:
            # No application SDK code is copied into the base directory.
            files=['runtime-api.json'] if a.task=='app' else ['runtime-api.json','runtime.json','airbase.binpkg','xiaotai-base.soc','debug/airbase.elf']
            for name in files:put(runtime/name,base/name)
    unpack(customer,cache)
    stage_product(customer)
    run(customer/'tools/build.py','app',*opts)
    from verify_calltest import inspect_elf
    inspect_elf(tools['bin'],dist/a.version/'xiaotai.elf',a.mode)
    if a.mode=='online':
        from hm_audit import audit
        audit(work, a.version)
    if fresh:
        run(customer/'tools/build.py','install',*opts)
    if a.task!='app':
        run(customer/'tools/build.py','test' if fresh else 'test-app',*opts)
        run(ROOT/'tests/fault_replay.py',work)
        run(ROOT/'tests/behavior_replay.py',work,a.version)
        if a.mode=='online':
            run(ROOT/'tests/check_ram.py',work,a.version)
            run(ROOT/'tests/ui_replay.py',work,a.version,'--hm')
            # Keep real capture routing, echo/talk retention and Opus overlap
            # in the default release test path. These are ARM-only fixtures.
            for item in ('duplex_routes','duplex_signals','duplex_chain','duplex_levels','ai_acoustic','wx_aec_rate','aec_extremes','wx_timing',
                         'ai_budget','ai_gain','ai_loud','ai_rooms','ai_playout','wx_overlap'):
                run(ROOT/'tests'/(item+'.py'),work,a.version)
    print('Product',a.mode,a.version,digest(dist/a.version/'xiaotai-app.bin'))
if __name__=='__main__':main()
