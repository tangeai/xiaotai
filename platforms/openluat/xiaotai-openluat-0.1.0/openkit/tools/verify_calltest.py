"""Validate a pinned diagnostic ELF or assert absence of loopback in release."""
import subprocess
from pathlib import Path

def inspect_elf(bin_path,elf,mode):
    def run(tool,*opts):
        binary=Path(bin_path)/('arm-none-eabi-'+tool+'.exe')
        if not binary.is_file():binary=binary.with_suffix('')
        return subprocess.check_output([str(binary),*opts,str(elf)]).decode('utf8','replace')
    names={row.split()[-1] for row in run('nm','--defined-only').splitlines() if len(row.split())>=3}
    if any('local_ack' in n.lower() for n in names):
        raise RuntimeError('Unexpected local AI acknowledgement in Air image')
    wraps=['svc_connect_whip_offer','tgtrp_connection_whip_create_offer_sdp',
           'lwip_socket','lwip_sendto','lwip_sendmsg','lwip_bind','lwip_close','lwip_connect','lwip_getaddrinfo',
           'demo_binding_service_context_current','demo_tirtc_is_ready']
    wraps.extend('demo_tirtc_'+n for n in ['send_audio','send_video','whip_connect',
        'get_send_buffer_used','session_release','subscribe_video','subscribe_audio','send_command','disconnect'])
    required={'air_call_selftest',*('__wrap_'+n for n in wraps)}
    if mode!='calltest':
        if required.intersection(names) or any(n.startswith('ct_run.') or n=='ct_peer' for n in names):
            raise RuntimeError('Unexpected local test code in product ELF')
        return
    if required-names:
        raise RuntimeError('Missing isolated call adapters '+str(sorted(required-names)))
    def body(name):
        return run('objdump','-d','--disassemble='+name)
    for fn,target in [('TiRtcWhipConnect','__wrap_svc_connect_whip_offer'),
                      ('TiRtcWhipConnect','__wrap_tgtrp_connection_whip_create_offer_sdp'),
                      ('__wrap_svc_connect_whip_offer','TiRtcWhipAccept')]:
        if '<'+target+'>' not in body(fn):
            raise RuntimeError('Missing local WHIP test link from '+fn+' to '+target)
    if 'TiRtcSendVideoStream' not in names:
        raise RuntimeError('TiRTC video transport missing')
    # The one branch outside each wrapper is its own call to the real lwIP
    # implementation. Reject a second path to the real socket exporter.
    code=run('objdump','-d')
    for name in ('lwip_sendmsg','lwip_sendto','lwip_connect','lwip_socket','lwip_bind','lwip_getaddrinfo'):
        dest='<'+name+'>'
        owned=[n for n in names if n=='__wrap_'+name or n.startswith('__wrap_'+name+'.part.')]
        if code.count(dest)!=2 or not any(dest in body(n) for n in owned):
            raise RuntimeError('Unverified UDP boundary '+name)
