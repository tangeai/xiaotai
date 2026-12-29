"""Rebuild the Air780EHV customer application. No device access."""
from pathlib import Path
import os, sys, hashlib, shutil, argparse, subprocess, json, re
here=Path(__file__).resolve().parent
project=here.parent
kit=here/'openkit'
base=project/'xiaotai-openluat-0.7.0/openkit/firmware/base'
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def js(p):return json.loads(p.read_bytes())
def verify():
    if not __debug__:raise RuntimeError('Use python without -O')
    for row in (here/'SHA256SUMS').read_text(encoding='utf-8').splitlines():
        digest,name=row.split('  ',1)
        file=(here/name).resolve()
        assert file.is_relative_to(here) and sha(file)==digest,name
    cfg=js(here/'openkit/firmware/app/app.json')
    assert cfg['version']=='0.1.0' and cfg['imports_crc']=='0xd4efc6c4'
    assert cfg['runtime']==sha(base/'airbase.binpkg')=='379e541704b686480da5cd038f5b94a629ef9d2f667345b3bade2ed663369639'
    assert cfg['sha256']==sha(here/'openkit/firmware/app/xiaotai-app.bin')=='57e32a1f9f9bf0a0904f0241f199e705469e6a9571874ec75f38487e17a13001'
    flash=kit/'firmware/app'
    assert sha(flash/'xiaotai-install.soc')==js(flash/'install.json')['install_soc']=='9ed10d0788c5585de3e2193b55c6c56e3784ce26ed3ffec492eb43180993ea80'
    assert sha(flash/'xiaotai-install.binpkg')==js(flash/'install.json')['install_binpkg']=='b897fe8eeac732303f211ba67b34198f4aa5ded831bb38f75131ce488a158b24'
    assert js(flash/'native-test.json')['install']==sha(flash/'xiaotai-install.soc')
    assert js(here/'checks/hm-replay.json')['image_sha256']==cfg['sha256']
    assert js(flash/'modes.json')=={'mode':'online','rotate180':True}
    vendor=kit/'app/third_party/luat_speexdsp'
    manifest=js(vendor/'SOURCE.json')
    assert manifest['commit']=='8811210ea599d911f4c98acc323578830b17869e'
    for rel,item in manifest['files'].items():assert sha(vendor/rel)==item['source_sha256'],rel
    print('Verified release, prior base and OpenLuat sources',cfg['sha256'])
    return cfg
def pack_optimized(fw,out):
    """Compose the flashable package against the existing runtime. No device I/O."""
    cache=project/'xiaotai-openluat-deps'
    stock=project/'xiaotai-openluat-0.7.0/firmware/recovery/LuatOS-SoC_V2028_Air780EHV_14.soc'
    seed=kit/'seed/tools'
    factory=kit/'firmware/app'
    from tempfile import TemporaryDirectory
    from unittest.mock import patch
    import zipfile
    sys.path.insert(0,str(seed))
    from transport import seven_for,verify_inputs
    from install import install
    # Use only the pinned application, the vendor linker and the released API.
    source=fw/'dist/0.1.0'
    assert sha(source/'xiaotai-app.bin')==sha(factory/'xiaotai-app.bin')
    assert js(source/'modes.json')=={'mode':'online','rotate180':True}
    assert (fw/'test-env').is_dir() and (fw.parent/'customer/tools/native_test.py').is_file()
    assert fw.drive.upper()=='D:' and not out.is_relative_to(fw)
    assert out.drive.upper()=='D:' and not out.exists() and not out.is_relative_to(here)
    out.mkdir(parents=True)
    for name in ('app.json','app-test.json','xiaotai-app.bin','xiaotai.elf','modes.json','hm-audit.json'):
        shutil.copyfile(source/name,out/name)
    env=dict(os.environ)
    with TemporaryDirectory(prefix='compose_',dir=out) as directory, patch.dict(os.environ):
        tmp=Path(directory)
        for k in ('TMP','TEMP','TMPDIR'):os.environ[k]=env[k]=str(tmp)
        env['PYTHONPATH']=str(fw/'test-env')
        seven=seven_for(tmp,cache)
        sdk=cache/'csdk.zip'
        assert sha(sdk)==js(kit/'seed/dependencies.json')['csdk.zip']['sha256']
        fc=tmp/'fcelf.exe'
        with zipfile.ZipFile(sdk) as z:
            item,=[i for i in z.namelist() if i.endswith('/PLAT/tools/fcelf.exe')]
            fc.write_bytes(z.read(item))
        assert sha(fc)=='9677c8a5dfcb0da15e284163faefdc30d7058139de7f3d3fd97fa490e349577f'
        install(base,out,seven,fc,out)
        # openkit assembles the live panel test, the EC718HM PSRAM map and
        # the CRC-check execution budget during customer preparation.
        test=fw.parent/'customer/tools/native_test.py'
        assert sha(test)=='2e988b277f88adbcbdf8ef29120fa33f1dbbb71bab1a792fa264040a0f555274'
        subprocess.run([sys.executable,'-B','-X','utf8',test,'--base',base,'--app',out,'--seven',seven],cwd=tmp,env=env,check=True)
        for mode in ('Install','Update'):
            record=verify_inputs(base,out,cache,mode,seven,stock)
            assert record['version']=='0.1.0' and record['app_sha256']==sha(factory/'xiaotai-app.bin')
            assert record['app_start']=='0x350000' and record['app_end']=='0x4d9000' and record['protected_from']=='0x4ee000'
        # fcelf stores the Unix packaging time in the native container.
        a=(factory/'xiaotai-install.binpkg').read_bytes()
        b=(out/'xiaotai-install.binpkg').read_bytes()
        assert a[:12]==b[:12] and a[16:]==b[16:]
        assert js(out/'install.json')['segments']==js(factory/'install.json')['segments']
        print('Verified four ROM images, equal except for the container timestamp.')
        print('Keep the released SOC with its checksum. Rebuilt images are for comparison.')

def main():
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--work',type=Path,help='An empty ASCII path outside the release on D: (omit to verify only)')
    cli.add_argument('--reuse-tools',type=Path,help='Previously verified GCC and SDK tools FW directory, read only')
    cli.add_argument('--compose-from',type=Path,help='Verify and package a completed FW directory')
    cli.add_argument('--output',type=Path,help='New directory on D for --compose-from')
    args=cli.parse_args()
    if bool(args.compose_from)!=bool(args.output) or (args.compose_from and (args.work or args.reuse_tools)):
        cli.error('Specify --compose-from and --output together, separately from --work')
    meta=verify()
    if args.compose_from:
        pack_optimized(args.compose_from.resolve(),args.output.resolve())
        return
    if not args.work:return
    work=args.work.resolve()
    assert work.drive.upper()=='D:' and here.drive.upper()=='D:'
    assert re.fullmatch(r'D:[a-zA-Z0-9_./-]+',work.as_posix(),flags=re.I)
    assert not here.is_relative_to(work) and not work.is_relative_to(here)
    assert not work.exists() or not any(work.iterdir())
    fw=work/'FW'
    fw.mkdir(parents=True)
    (work/'.air-openkit').touch()
    tmp=work/'tmp';tmp.mkdir()
    if args.reuse_tools:
        ref=args.reuse_tools.resolve()
        assert ref.drive.upper()=='D:'
        cache=js(ref/'paths.json')
        for k in ['bin','sdk']:
            path=Path(cache[k]).resolve()
            assert path.is_relative_to(ref) and path.is_dir()
        shutil.copyfile(ref/'paths.json',fw/'paths.json')
    env=dict(os.environ)
    env.update({k:str(tmp) for k in ['TMP','TEMP','TMPDIR']})
    env.update(PYTHONDONTWRITEBYTECODE='1',PYTHONUTF8='1',PYTHONPYCACHEPREFIX=str(work/'pycache'),
               PYTHONUSERBASE=str(work/'pyuser'),XDG_CACHE_HOME=str(work/'cache'),PIP_CACHE_DIR=str(work/'pip'))
    def run(*args):
        subprocess.run([sys.executable,'-B','-u','-X','utf8',*map(str,args)],env=env,cwd=work,check=True)
    run(kit/'tools/openkit.py','update','--mode','online','--work',work,'--base',base,
        '--assets',project/'Air780Exx_V1.4_TiRTC','--cache',project/'xiaotai-openluat-deps','--version','0.1.0')
    run(kit/'tests/aec_cost.py',fw,'0.1.0')
    for case in ['ui_replay','web_voice','web_controls','camera_axis']:
        run(kit/('tests/'+case+'.py'),fw,'0.1.0')
    for case in ['portcheck','pipeline','retry','web_wire','capture_ring']:
        run(here/('checks/'+case+'.py'),fw,'0.1.0')
    out=fw/'dist/0.1.0'
    assert sha(out/'xiaotai-app.bin')==meta['sha256']==js(out/'app-test.json')['app']
    assert js(out/'app-test.json')['base']==meta['runtime']==sha(fw/'dist/base/airbase.binpkg')
    assert len(js(fw/'ui-replay/0.1.0/hm-replay.json')['case_ids'])>=17
    assert sha(base/'airbase.binpkg')==meta['runtime']
    pack_optimized(fw, work/'install')
    print('Rebuilt and re-tested application byte-for-byte, original runtime intact',meta['sha256'])
if __name__=='__main__':main()
