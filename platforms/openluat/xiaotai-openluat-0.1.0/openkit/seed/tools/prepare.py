"""Recreate an isolated build area from pinned offline inputs. Never patches a user's SDK."""
import argparse,hashlib,sys,tarfile,zipfile,shutil,json,os,subprocess,re
from arm import Path,ROOT,need,run,dump

def check(file,digest,algo='sha256'):
    with file.open('rb') as handle:
        actual=hashlib.file_digest(handle,algo).hexdigest()
    need(actual==digest,'Wrong '+algo+' for '+str(file))
    print('Verified',file.name,flush=True)

def safe(root,rel):
    path=(root/rel).resolve()
    need(':' not in rel and '..' not in Path(rel).parts and path.is_relative_to(root.resolve()),
         'Unsafe archive path')
    return path

def extract_zip(source,dest,strip=False,luatos=False):
    with zipfile.ZipFile(source) as z:
        for m in z.infolist():
            if m.is_dir(): continue
            rel=m.filename.split('/',1)[1] if strip else m.filename
            if luatos:
                if rel.split('/')[0] not in ('lua','luat','components','LICENSE'):continue
                if m.file_size>5120000 and not rel.endswith(('.c','.h')):continue
            target=safe(dest,rel)
            target.parent.mkdir(parents=True,exist_ok=True)
            target.write_bytes(z.read(m))

def extract_tirtc(source,dest):
    with tarfile.open(source,'r:gz') as tar:
        for m in tar.getmembers():
            if m.isdir():continue
            need(m.isfile(),'Unexpected SDK member')
            file=safe(dest,m.name.split('/',1)[1])
            file.parent.mkdir(parents=True,exist_ok=True)
            file.write_bytes(tar.extractfile(m).read())

def prepare(work,cache,assets):
    need(os.name=='nt','Requires Windows with tar.exe and Python 3.11+')
    need(re.fullmatch('[A-Za-z]:[a-zA-Z0-9_./-]+',work.as_posix()),'Use a plain ASCII path')
    need(not work.exists() or not any(work.iterdir()),'Choose an empty staging path')
    inputs={f.name:f for f in cache.iterdir() if f.is_file()}
    inputs.update({f.name:f for f in (assets/'03_sdk/TiRTC').glob('*2.6.3*.tgz')})
    inputs.update({f.name:f for f in (assets/'05_tools').glob('gcc*.zip')})
    hashes=json.loads((ROOT/'dependencies.json').read_text(encoding='utf8'))
    for k,d in hashes.items():
        need(k in inputs,'Missing '+k)
        check(inputs[k],d['sha256'])
    work.mkdir(exist_ok=True,parents=True)
    tree=work/'ec'
    sdk=tree/'sdk'
    extract_zip(inputs['csdk.zip'],sdk,strip=True)
    extract_zip(inputs['luatos.zip'],tree/'LuatOS',strip=True,luatos=True)
    extract_zip(inputs['xmake-v3.0.6.win64.zip'],work/'xmake-v3.0.6')
    gcc=inputs['gcc-arm-none-eabi-10-2020-q4-major-win32.zip']
    extract_zip(gcc,work/'gcc')
    extract_tirtc(next(v for k,v in inputs.items() if k.endswith('mini.tgz') and '2.6.3' in k),work/'app_sdk')
    libs=sdk/'PLAT/libs'
    pre=sdk/'PLAT/prebuild'
    for key,dest,mark,kind in [('ec718hm',libs/'ec718hm',libs/'ec718hm','libs'),
                               ('prebuild',pre,pre/'FW','prebuild')]:
        archive=inputs['csdk_review_'+key+'.7z']
        m=json.loads(((pre if key=='prebuild' else libs)/'metas.json').read_text(encoding='utf8'))[kind]
        if key=='ec718hm':m=m[key]
        check(archive,m['sha1'],'sha1')
        need(archive.stat().st_size==m['size'],'Archive size')
        dest.mkdir(exist_ok=True,parents=True)
        for rel in run(['tar','-tf',archive]).splitlines():safe(dest,rel)
        run(['tar','-xf',archive,'-C',dest])
        (mark/m['sha1']).touch()
    need((pre/'FW/lib/gcc/ec718hm/oc/cp-demo-flash.bin').is_file(),'Standard CP missing')
    gccbin=work/'gcc'/gcc.stem.removesuffix('-win32')/'bin'
    need((gccbin/'arm-none-eabi-gcc.exe').is_file(),'Missing GCC executable')
    paths=dict(tree=str(tree),inputs=str(cache),bin=str(gccbin),
               sdk=str(work/'app_sdk'),xmake=str(work/'xmake-v3.0.6/xmake/xmake.exe'))
    dump(work/'paths.json',paths)
    print('Local tool paths:',work/'paths.json')

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--work',required=True,type=Path)
    p.add_argument('--cache',type=Path,default=ROOT.parent/'xiaotai-openluat-deps')
    p.add_argument('--assets',type=Path,default=ROOT.parent/'Air780Exx_V1.4_TiRTC')
    args=p.parse_args()
    prepare(args.work.resolve(),args.cache.resolve(),args.assets.resolve())
