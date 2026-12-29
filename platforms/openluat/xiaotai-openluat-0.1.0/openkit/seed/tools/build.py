"""Windows native builds. No serial access. Use prepare.py or prepare_app.py once."""
import argparse,json,os,re,sys,subprocess,tempfile
from arm import ROOT,Path,need,sha

def build(args,scratch):
    work=args.work.resolve()
    c=json.loads((work/'paths.json').read_bytes())
    tools=ROOT/'tools'
    dist=work/'dist'
    runtime=args.base.resolve() if args.base else dist/'base'
    need(re.fullmatch(r'[0-9]+\.[0-9]+\.[0-9]+',args.version),'Bad application version')
    folder=dist/args.version
    env=dict(os.environ,PYTHONUTF8='1',PYTHONDONTWRITEBYTECODE='1')
    def run(name,*opts):
        subprocess.run([sys.executable,'-u','-B',tools/name,*opts],cwd=work,env=env,check=True)
    def seven():
        if not args.seven and 'xmake' not in c:
            # Packaging and tests may inspect a supplied binary base. The
            # compile-only "app" command never reads the base or this tool.
            from transport import seven_for
            return seven_for(scratch,args.cache.resolve())
        binary=args.seven.resolve() if args.seven else Path(c['xmake']).parent/'winenv/bin/7z.exe'
        need(binary.is_file(),'Supply --seven for checks made from an app-only environment')
        return binary
    if args.task in ['base','all']:
        need(not args.base,'Do not replace a prebuilt base. Omit --base to build one in work/dist.')
        opts=[v for k in ('tree','inputs','bin','xmake') for v in ('--'+k,c[k])]
        if args.resume:opts+=['--resume']
        run('base_build.py',*opts)
        run('export_base.py','--tree',c['tree'],'--out',runtime,'--bin',c['bin'],'--seven',seven())
    if args.task in ['app','all','update']:
        api=runtime/'runtime-api.json'
        need(api.is_file(),'Provide --base pointing to the folder with runtime-api.json')
        features=[]
        if args.light_test:features.append('--light-test')
        if args.light_invert:features.append('--light-invert')
        run('app_build.py','--bin',c['bin'],'--sdk',c['sdk'],'--api',api,'--out',folder,
            '--version',args.version,*features)
    if args.task in ['install','all']:
        fc=Path(c['tree'])/'sdk/PLAT/tools/fcelf.exe'
        need(sha(fc.read_bytes())=='9677c8a5dfcb0da15e284163faefdc30d7058139de7f3d3fd97fa490e349577f','Unknown fcelf')
        run('install.py','--base',runtime,'--app',folder,'--out',folder,'--fc',fc,'--seven',seven())
    if args.task in ['test','all','update','test-app']:
        deps=work/'test-env'
        if not deps.exists():
            cache=args.cache.resolve()/'test-wheels'
            subprocess.run([sys.executable,'-m','pip','install','--disable-pip-version-check',
                '--no-index','--no-deps','--require-hashes','--find-links',cache,
                '-r',tools/'test-requirements.txt','--target',deps],check=True,env=env)
        env['PYTHONPATH']=str(deps)
        opts=['--app-only'] if args.task in ['update','test-app'] else []
        run('native_test.py','--base',runtime,'--app',folder,'--seven',seven(),*opts)
    print('Finished',args.task,runtime if args.task=='base' else folder)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('task',choices=['base','app','install','test','test-app','update','all'])
    p.add_argument('--work',required=True,type=Path)
    p.add_argument('--base',type=Path,help='Prebuilt runtime folder. app needs only runtime-api.json')
    p.add_argument('--seven',type=Path,help='7z.exe (only for packages or tests)')
    p.add_argument('--cache',type=Path,default=ROOT.parent/'xiaotai-openluat-deps')
    p.add_argument('--resume',action='store_true')
    p.add_argument('--light-test',action='store_true')
    p.add_argument('--light-invert',action='store_true')
    p.add_argument('--version',default='0.2.6')
    with tempfile.TemporaryDirectory(prefix='xttool_') as tmp:
        build(p.parse_args(),Path(tmp))
