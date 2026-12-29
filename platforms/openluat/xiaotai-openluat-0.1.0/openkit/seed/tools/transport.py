"""Offline firmware checks via the vendor SOC inspector. No device access."""
import argparse,json,subprocess,zipfile,tempfile
from arm import ROOT,Path,need,sha
from images import START,END,pkg_read
from install import member,verify

CLI='8fa651974739acdf62d68ddf8bd973bee21b575ab4e5b817ae43ab3ee821b887'
FACTORY='d6f3383797c6b09ea8c839c0c236bad7216fb3b31d437748b4f2e35be5846f53'
ZFILES={
    '7z.exe':'707f415d7d581edd9bce99a0429ad4629d3be0316c329e8b9ebd576f7ab50b71',
    '7z.dll':'e79ddfb6319dbf9bac6382035d23597dad979db5e71a605d81a61ee817c1e812'
}
def seven_for(work,cache):
    archive=cache/'xmake-v3.0.6.win64.zip'
    pins=json.loads((ROOT/'dependencies.json').read_bytes())
    need(sha(archive.read_bytes())==pins[archive.name]['sha256'],'Unknown tool archive')
    with zipfile.ZipFile(archive) as z:
        for name,digest in ZFILES.items():
            data=z.read('xmake/winenv/bin/'+name)
            need(sha(data)==digest,'Invalid '+name)
            (work/name).write_bytes(data)
    return work/'7z.exe'

def verify_inputs(base,app,cache,mode,seven,stock):
    need(mode in ('Install','Update'),'Unknown action')
    cli=cache/'luatos-cli.exe'
    need(sha(cli.read_bytes())==CLI,'Need the verified download CLI')
    need(sha(stock.read_bytes())==FACTORY,'Keep a verified factory recovery package before writing')
    factory=pkg_read(member(seven,stock,'luatos.binpkg'),'stock')
    full=mode=='Install'
    soc=app/'xiaotai-install.soc' if full else base/'xiaotai-base.soc'
    segments,image,api=verify(base,app,seven,soc if full else None)
    need(all(len(segments[k])==len(factory[k]) for k in ('BL','CP')),'BL/CP boundaries changed')
    need(len(segments['AP'])+len(image)<=len(factory['AP']) and START+len(image)<=END,'Protected flash')
    report=app/('native-test.json' if full or not (app/'app-test.json').is_file() else 'app-test.json')
    check=json.loads(report.read_bytes())
    if check.get('tone_map') is not None:
        need(check['tone_map']['checked']==65536 and check['tone_map']['brighter']>45000,'Untested display curve')
    need(check['app']==sha(image) and check['base']==api['base_package'],'Tested binaries differ')
    need(check['version']=='v2.6.3' and len(check['rejected'])==13 and len(check['sha256_input_lengths'])==7
        and check['lcd_rgb565_le']=='00f8e0071f00e0ffff071ff8ffff0000','Native test incomplete')
    if full:
        need(check['install']==sha(soc.read_bytes()),'Untested package')
    info=subprocess.check_output([str(cli),'soc','info',str(soc)],encoding='utf8',errors='replace')
    need('ec7xx' in info and 'Script Addr:350000' in info,'Check the CLI partition address')
    return dict(mode=mode,abi=api['crc'],version=json.loads((app/'app.json').read_bytes())['version'],
        app_sha256=sha(image),soc_sha256=sha(soc.read_bytes()),base_package=api['base_package'],
        app_start=hex(START),app_end=hex(START+len(image)),protected_from=hex(END),
        image_bytes=len(image),cli_sha256=CLI)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--mode',choices=['Install','Update'],required=True)
    for name in ['base','app','cache','stock']:p.add_argument('--'+name,type=Path,required=True)
    a=p.parse_args()
    with tempfile.TemporaryDirectory(prefix='xtverify_') as tmp:
        seven=seven_for(Path(tmp),a.cache.resolve())
        print(json.dumps(verify_inputs(a.base.resolve(),a.app.resolve(),a.cache.resolve(),
            a.mode,seven,a.stock.resolve())))
