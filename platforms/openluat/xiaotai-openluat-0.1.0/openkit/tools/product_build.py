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
            '-DTIRTC_F9_WX_SQUARE_VIDEO=0','-DTIRTC_CALL_MEDIA_DIAGNOSTICS=0','-DTIRTC_RECORDER=1','-DTIRTC_RECORDER_DMA=0',
            '-Werror=implicit-function-declaration','-Werror=incompatible-pointer-types']
    flags.extend('-I'+str(d)for d in [*(d for d in sorted(H.iterdir()) if d.is_dir()),P/'json',P/'opus/include'])
    flags.append('-I'+str(Path(flags[flags.index(str(ROOT/'platforms/common/include'))+2]).parent))
    mode=os.getenv('AIR_MODE','local')
    need(mode in ('local','diagnostic','online','manual','calltest'),'Unknown AIR_MODE')
    import json
    rot=os.environ.get('AIR_ROTATE_180','1')
    need(rot in ('0','1'),'Bad mounting option')
    flags.append('-DAIR_ROTATE_180='+rot)
    (out/'modes.json').write_text(json.dumps(dict(mode=mode,rotate180=bool(int(rot))),indent=2),encoding='utf8')
    flags+=['-DAIR_ONLINE='+str(int(mode in ('online','manual'))),'-DAIR_MANUAL='+str(int(mode=='manual')),'-DAIR_SELFTEST='+str(int(mode=='diagnostic'))]
    if mode=='calltest':
        flags.append('-DAIR_CALLTEST=1')
    flags.extend(('-DTIRTC_BOARD_NT26F9D0=1 -DTIRTC_DEV_OPUS_ENABLE=1 -DTIRTC_PREFS_BASE_ABI_VERIFIED=1 '
                  '-DTIRTC_F9_AV_FOCUS=1 -DTIRTC_F9_AV_VIDEO_PRIORITY=14 -DTIRTC_F9_AV_AUDIO_PRIORITY=15 '
                  '-DTIRTC_F9_DEV_VIDEO_AUDIO=1 -DTIRTC_F9_WX_CAPTURE_RING=1 -DTIRTC_F9_CALL_AUDIO_QOS=1 '
                  '-DTIRTC_F9_G711_FAST=1 -DTIRTC_F9_WX_ADAPTIVE_PLAYOUT=1 -DTIRTC_F9_WX_PLAY_RETRY_CACHE=1 '
                  '-DTIRTC_LOCAL_ACK_ENABLE=0 -DHWDEMO_GROUP_ROOM_EN -DHWDEMO_BINDING_EN -DDEMO_AI_AUDIO_AEC_ENABLE=1 '
                  '-DTIRTC_BOARD_AIR780EHV=1 -DTIRTC_VIDEO_RX_PRIORITY=16').split())
    baseflags=[i for i in flags if not i.startswith(('-DXT_VERSION=','-DXT_IMPORT_CRC='))]
    head=signature(sorted((P/'air').rglob('*.h'))+sorted((P/'compat').rglob('*.h'))+
                   sorted((ROOT/'platforms/common/include').glob('*.h'))+sorted(H.rglob('*.h'))+
                   sorted(H.rglob('*.inc')))
    conf=signature([H/'ui/lv_conf.h',*sorted(LV.rglob('*.h'))])
    files=sorted((LV/'src').rglob('*.c'))+sorted((H/'ui').rglob('*.c'))+sorted((P/'air').rglob('*.c'))
    files+=[H/'user_main.c',H/'resource_store/embedded_assets.c',H/'media/g711_codec.c',H/'media/opus_codec.c',
            H/'resources/tirtc_resources.c',P/'json/cJSON.c']
    for folder in 'platform contacts calls remote runtime ai preferences group status'.split():
        files+=[q for q in sorted((H/folder).glob('*.c'))if q.name!='tirtc_mqtt_compat.c']
    if '-DTIRTC_RECORDER=1' in flags:files+=[q for q in sorted((H/'recorder').glob('*.c')) if q.name!='https.c']
    if mode=='diagnostic':files.append(P/'diagnostics/loop.c')
    dsp=P/'third_party'/'luat_speexdsp'
    # Only MDF and its fixed-point FFT are needed. Do not propagate these flags to Opus.
    files += [dsp/'libspeexdsp'/s for s in ('mdf.c','fftwrap.c','kiss_fft.c','kiss_fftr.c')]
    dsp_head=signature(sorted(dsp.rglob('*.h')))
    errors=[]
    for old in work.glob('*.err'):old.unlink()
    def one(f):
        local=f.is_relative_to(P/'air') or f.is_relative_to(P/'diagnostics')
        opts=(flags+['-Werror']) if local else (baseflags if f.is_relative_to(LV) else flags)
        if f == P/'air/echo.c' or f.is_relative_to(dsp):
            opts=[*opts,'-I'+str(dsp/'include'),'-I'+str(dsp/'port')]
            if f.is_relative_to(dsp):
                opts+=[ '-DUSE_KISS_FFT=1','-DFIXED_POINT=1','-DOS_SUPPORT_CUSTOM=1',
                        '-DRELEASE=1','-fno-strict-aliasing','-fwrapv','-O3' ]
        if f == P/'json/cJSON.c':
            opts = [*opts, '-Dstrtod=air_json_number']
        if f.is_relative_to(LV):
            opts=[i for i in opts if not i.startswith(('-DTIRTC_', '-DHWDEMO','-DDEMO_','-DAIR_'))]
        key=signature([str(arm.bin),*opts,str(f),f,conf,dsp_head if f.is_relative_to(dsp) or f==P/"air/echo.c" else "",'' if f.is_relative_to(LV) else head])
        out=work/(f.stem+'-'+key[:18]+'.o')
        if not out.is_file():
            tmp=out.with_suffix('.tmp')
            try:msg=arm('gcc',*opts,'-c',f,'-o',tmp)
            except RuntimeError as exc:
                (work/(f.stem+'.err')).write_text(str(exc),encoding='utf8')
                errors.append(f.name)
                return None
            if 'warning:' in msg:(work/(f.stem+'.warnings')).write_text(msg,encoding='utf8')
            os.replace(tmp,out)
        return out
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        objs=list(pool.map(one,files))
    if errors:raise RuntimeError('Compile diagnostics in '+str(work)+' '+str(errors))
    # One archive avoids command line length limits. Force the independent app entry.
    archive=out/'product.a'
    response=out/'objects.rsp'
    response.write_text('\n'.join('"'+p.as_posix()+'"' for p in objs),encoding='utf8')
    if archive.exists():archive.unlink()
    arm('ar','rcs',archive,'@'+str(response))
    from opus_build import build as opus
    libs=opus(arm,out.parent/'opus')
    wraps=['-Wl,--wrap='+n for n in ('tgtrp_connection_set_on_error','freertos_ThreadCreateWithStackSize','app_log_time','printf','Logf','sha256_hmac')]
    if mode=='calltest':
        wraps+=['-Wl,--wrap='+name for name in (
            'demo_tirtc_send_audio','demo_tirtc_send_video','demo_tirtc_get_send_buffer_used',
            'demo_tirtc_subscribe_audio','demo_tirtc_subscribe_video','demo_tirtc_send_command',
            'demo_tirtc_disconnect','demo_tirtc_cancel_expected_incoming','demo_tirtc_session_release',
            'demo_tirtc_whip_connect','demo_binding_service_context_current','demo_tirtc_is_ready',
            'svc_connect_whip_offer','tgtrp_connection_whip_create_offer_sdp',
            'lwip_socket','lwip_sendto','lwip_sendmsg','lwip_bind','lwip_close','lwip_connect','lwip_getaddrinfo')]
    if mode=='calltest':
        # Expand just the WHIP API archive member into a relocatable object.
        # Otherwise link-time optimisation inlines the online service call
        # before ld can redirect it to the isolated in-memory test broker.
        include=Path(flags[flags.index(str(ROOT/'platforms/common/include'))+2])
        sdk=next(d for d in include.parents if (d/'lib/libTiRTC.a').is_file())
        lib=sdk/'lib/libTiRTC.a'
        need(hashlib.sha256(lib.read_bytes()).hexdigest()=='ed0d973d83825bca3c2185f59552be69b54407b298a4c83ca8e8ed68c44df9fa',
             'Loopback fixture requires the tested 2.6.3 mini ABI')
        raw=out/'tiRTC.o'
        obj=out/'rtc_test_native.o'
        ar=arm.bin/('arm-none-eabi-ar.exe' if os.name=='nt' else 'arm-none-eabi-ar')
        subprocess.run([ar,'x',lib.resolve(),'tiRTC.o'],cwd=out,check=True)
        arm('gcc','-mcpu=cortex-m3','-mthumb','-mfloat-abi=soft','-fshort-enums','-ffunction-sections',
            '-fdata-sections','-nostdlib','-Os','-flto','-flinker-output=nolto-rel','-r',raw,'-o',obj)
        wraps.append(obj)
    return [*wraps,'-Wl,-u,xt_entry,-u,mbedtls_md_info_from_type,-u,TiRtcInit,-u,TiRtcStart,-u,TiRtcGetVersion,-u,TiRtcStop,-u,TiRtcUninit',archive,libs]
