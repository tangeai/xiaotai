"""Prepare only GCC and TiRTC. Does not read vendor CSDK, XMake or platform sources."""
import argparse,json,re
from arm import ROOT,Path,need,dump
from prepare import check,extract_zip,extract_tirtc

def prepare_app(work,assets):
    need(re.fullmatch('[A-Za-z]:[a-zA-Z0-9_./-]+',work.as_posix()),'Use a plain ASCII path')
    need(not work.exists() or not any(work.iterdir()),'Choose an empty application build directory')
    manifest=json.loads((ROOT/'dependencies.json').read_bytes())
    gcc=assets/'05_tools/gcc-arm-none-eabi-10-2020-q4-major-win32.zip'
    rtc=assets/'03_sdk/TiRTC'/next(s for s in manifest if s.endswith('mini.tgz'))
    for f in [gcc,rtc]:check(f,manifest[f.name]['sha256'])
    work.mkdir(exist_ok=True,parents=True)
    extract_zip(gcc,work/'gcc')
    extract_tirtc(rtc,work/'app_sdk')
    gccbin=work/'gcc'/gcc.stem.removesuffix('-win32')/'bin'
    need((gccbin/'arm-none-eabi-gcc.exe').is_file(),'Missing compiler')
    dump(work/'paths.json',dict(bin=str(gccbin),sdk=str(work/'app_sdk')))
    print('App toolchain ready in',work)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--work',required=True,type=Path)
    p.add_argument('--assets',type=Path,default=ROOT.parent/'Air780Exx_V1.4_TiRTC')
    a=p.parse_args()
    prepare_app(a.work.resolve(),a.assets.resolve())
