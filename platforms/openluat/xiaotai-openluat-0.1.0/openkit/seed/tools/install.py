"""Compose a first installation. No compilation or relinking and no serial I/O."""
import argparse,json,shutil,subprocess,tempfile,struct,zlib
from arm import Path,need,sha,run,dump
from images import APP_XIP,START,END,LIMIT,BOOT,pkg_read,check_app,table_bytes

def member(seven,soc,name):
    return subprocess.check_output([str(seven),'e','-so',str(soc),name])

def verify(runtime,appdir,seven,soc=None):
    base_soc=runtime/'xiaotai-base.soc'
    meta=json.loads((runtime/'runtime.json').read_bytes())
    api=json.loads((runtime/'runtime-api.json').read_bytes())
    manifest=json.loads((appdir/'app.json').read_bytes())
    app=(appdir/'xiaotai-app.bin').read_bytes()
    need(sha(base_soc.read_bytes())==meta['soc'],'Base SOC changed')
    need(sha(app)==manifest['sha256'],'Application binary changed')
    pkg=member(seven,base_soc,'airbase.binpkg')
    need(sha(pkg)==api['base_package']==meta['base_package']==manifest['runtime'],'Build mismatch')
    need((runtime/'airbase.binpkg').read_bytes()==pkg,'Base package changed')
    images=pkg_read(pkg)
    pos=api['table_address']-(0x800000+BOOT['AP'][0])
    table=images['AP'][pos:pos+4*(1+len(api['imports']))]
    need(pos>=0 and table==table_bytes(api),'Service table changed')
    need((api['origin'],api['limit'])==(APP_XIP,LIMIT),'Bad application range')
    check_app(app,api)
    for archive in [base_soc]+([soc] if soc else []):
        info=json.loads(member(seven,archive,'info.json'))
        d=info['download']
        need([int(d[k],16) for k in ('bl_addr','core_addr','script_addr','fs_addr')]==
             [0x3000,0x91000,START,0x6d4000],'Unsafe addresses')
        script=info['rom']['fs']['script']
        need((int(script['offset'],16),script['size'],script['type'])==(START,LIMIT//1024,'raw'),
             'Wrong application region')
        need(info['rom']['file']=='airbase.binpkg' and info['script']['use-luac'] is False,'Wrong transport')
    if soc:
        info=json.loads(member(seven,soc,'info.json'))
        need(info['user']['version']==manifest['version'],'Stale release version')
        packed=pkg_read(member(seven,soc,'airbase.binpkg'),'install')
        need(packed==dict(images,APP=app),'Install does not reproduce base + app')
    return images,app,api

def install(runtime,appdir,seven,fc,out):
    images,app,api=verify(runtime,appdir,seven)
    out.mkdir(parents=True,exist_ok=True)
    soc=out/'xiaotai-install.soc'
    with tempfile.TemporaryDirectory(prefix='xtm_') as root:
        tmp=Path(root).resolve()
        stage=tmp/'soc'
        stage.mkdir()
        # EC718 downloads consume info.json and the one ROM container.
        # Project symbols, maps, trace DB, memory definitions and host paths
        # remain private and must not be part of the test distribution.
        src_soc=runtime/'xiaotai-base.soc'
        manifest=json.loads((appdir/'app.json').read_bytes())
        info=json.loads(member(seven,src_soc,'info.json'))
        info['user'].update(project='XiaoTai-Air780EHV-A11-V14',version=manifest['version'])
        dump(stage/'info.json',info)
        mem=tmp/'install.txt'
        mem.write_bytes(member(seven,src_soc,'mem_map.txt')+
            b'\n#define XT_PKGIMG_LNA (0x00B50000)\n#define XT_PKGIMG_LIMIT_SIZE (0x19E000)\n')
        cmd=[fc,'-M']
        for k,name,data in [('BL','ap_bootloader',images['BL']),('AP','ap',images['AP']),
                            ('CP','cp-demo-flash',images['CP']),('XT','xt_app',app)]:
            target=tmp/(name+'.bin')
            target.write_bytes(data)
            cmd+=['-input',target,'-addrname',k+'_PKGIMG_LNA',
                  '-flashsize',('BOOTLOADER' if k=='BL' else k)+'_PKGIMG_LIMIT_SIZE']
        pkg=tmp/'first.binpkg'
        run(cmd+['-pkgmode','1','-banoldtool','1','-productname','EC718HM_PRD','-def',mem,'-outfile',pkg],cwd=tmp)
        need(pkg_read(pkg.read_bytes(),'install')==dict(images,APP=app),'Segment mismatch')
        shutil.copyfile(pkg,stage/'airbase.binpkg')
        dest=tmp/'first.7z'
        run([seven,'a','-t7z','-mx=3','-mtc=off','-mta=off','-mtm=off',dest,'*'],cwd=stage)
        run([seven,'t',dest])
        verify(runtime,appdir,seven,dest)
        shutil.copyfile(dest,soc)
        shutil.copyfile(pkg,out/'xiaotai-install.binpkg')
    meta=dict(install_soc=sha(soc.read_bytes()),version=manifest['version'],
              install_binpkg=sha((out/'xiaotai-install.binpkg').read_bytes()),base_package=api['base_package'],
              app=sha(app),app_physical=[hex(START),hex(START+len(app))],protected_from=hex(END),
              segments={k:sha(blob) for k,blob in dict(images,APP=app).items()})
    dump(out/'install.json',meta)
    print('Verified 4 segments, first installation',meta['install_soc'],meta['app_physical'])

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for k in ('base','app','seven','fc','out'):
        p.add_argument('--'+k,type=Path,required=True)
    a=p.parse_args()
    install(a.base.resolve(),a.app.resolve(),a.seven.resolve(),a.fc.resolve(),a.out.resolve())
