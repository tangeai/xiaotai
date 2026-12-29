"""Compile the UI and product using only the installed application SDK."""
import hashlib,os,subprocess,concurrent.futures
from arm import ROOT,CFLAGS,Path,need
P=ROOT/'product'
H=P/'hm'
LV=P/'lvgl'
def signature(items):
    h=hashlib.sha256()
    for i in items:
        x=i.read_bytes() if isinstance(i,Path) else str(i).encode('utf8')
        h.update(hashlib.sha256(x).digest())
    return h.hexdigest()
def compile_app(arm,flags,out):
    work=out.parent/'obj'
    work.mkdir(exist_ok=True)
    flags=[str(i) for i in flags if i!='-Werror']
    flags+=['-I'+str(p) for p in [P/'air',P/'compat',H,H/'ui',LV]]
    flags+=['-DLV_CONF_PATH='+str((H/'ui/lv_conf.h').as_posix()),'-DTIRTC_EMBEDDED_UI_ASSETS=1',
            '-DTIRTC_VIDEO_DIRECT_VIEW_ENABLE=1','-DTIRTC_VIDEO_COMPACT_LAYOUT_ENABLE=1',
            '-DTIRTC_VIDEO_GUI_BACKPRESSURE_ENABLE=1','-DTIRTC_VIDEO_ACTIVE_GUI_PRIORITY_ENABLE=1',
            '-DTIRTC_F9_WX_SQUARE_VIDEO=0','-DTIRTC_CALL_MEDIA_DIAGNOSTICS=0','-DTIRTC_RECORDER=0',
            '-Werror=implicit-function-declaration','-Werror=incompatible-pointer-types']
    baseflags=[i for i in flags if not i.startswith(('-DXT_VERSION=','-DXT_IMPORT_CRC='))]
    head=signature(sorted((P/'air').rglob('*.h'))+sorted((P/'compat').rglob('*.h'))+
                   sorted((ROOT/'platforms/common/include').glob('*.h'))+sorted(H.rglob('*.h'))+
                   sorted(H.rglob('*.inc')))
    conf=signature([H/'ui/lv_conf.h',*sorted(LV.rglob('*.h'))])
    files=sorted((LV/'src').rglob('*.c'))+sorted((H/'ui').rglob('*.c'))+sorted((P/'air').rglob('*.c'))
    def one(f):
        local=f.is_relative_to(P/'air')
        opts=(flags+['-Werror']) if local else baseflags
        key=signature([str(arm.bin),*opts,str(f),f,conf,'' if f.is_relative_to(LV) else head])
        out=work/(f.stem+'-'+key[:18]+'.o')
        if not out.is_file():
            tmp=out.with_suffix('.tmp')
            msg=arm('gcc',*opts,'-c',f,'-o',tmp)
            if 'warning:' in msg:(work/(f.stem+'.warnings')).write_text(msg,encoding='utf8')
            os.replace(tmp,out)
        return out
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        objs=list(pool.map(one,files))
    # One archive avoids command line length limits. Force the independent app entry.
    archive=out/'product.a'
    response=out/'objects.rsp'
    response.write_text('\n'.join('"'+p.as_posix()+'"' for p in objs),encoding='utf8')
    if archive.exists():archive.unlink()
    arm('ar','rcs',archive,'@'+str(response))
    return ['-Wl,-u,xt_entry,-u,TiRtcInit,-u,TiRtcStart,-u,TiRtcGetVersion,-u,TiRtcStop,-u,TiRtcUninit',archive]
