"""In-memory device recorder exchange using synthetic metadata and an Ogg fixture.
Fake hooks implement the stream boundary, even the HTTP calls stay in the emulator.
"""
import json
import re
import struct

def check(m,sym,install,store,files,stream):
    u,call=m.u,m.call
    fixture=bytes(stream)
    name=b'offline-board'
    tenant=bytes(range(1,17))
    # The binding and stream symbols all refer to this isolated test VM.
    def binding(p,*_):
        u.mem_write(p,bytes(32)+name+bytes(64-len(name)))
    def owner_hash(p,*_):
        u.mem_write(p,tenant)
        return 1
    def fake_access(p,n,*_):
        value=b'offline-fixture-for-transfer-only'
        assert n>len(value)
        u.mem_write(p,value+b'\0')
        return 1
    for symbol in ('demo_binding_service_context','demo_binding_service_context_current',
                   'tirtc_network_is_ready'):
        install(symbol,lambda *_:1)
    install('rec_cancelled',lambda *_:0)
    install('demo_binding_get_snapshot',binding)
    install('demo_formal_mqtt_copy_token',fake_access)
    install('rec_binding_hash',owner_hash)
    install('liot_xPortGetFreeHeapSize',lambda *_:0x100000)
    install('liot_xPortGetMaximumFreeBlockSize',lambda *_:0x40000)
    u.mem_write(sym['s_rec_service'],b'\1')
    pipe='audio_asr_llm'
    scheme={'scheme_id':'lab_only','scheme_version':3}
    revision=12345678901
    selected={'effective_enabled':True,'schemes':[scheme],
              'accepted':[dict(codec='opus',container='ogg',sample_rate_hz=16000,channels=1,max_file_bytes=8192)]}
    settings={'policy':dict(enabled=True,allowed=True,revision=revision,monthly_limit=5,
                            monthly_audio_seconds=300,schemes=[scheme]),
              'usage':dict(used=5,audio_seconds=4),
              'schemes':[dict(scheme,pipeline=pipe,enabled=True,
                              limits=dict(max_file_bytes=8192,format_limits={'ogg':8192}))],
              'pipelines':{pipe:selected}}
    history=[]
    progress=[]
    packet=bytearray()
    reading=bytearray()
    opened=False
    recording_id=None
    bad_receipt=True
    def connect(host,port,timeout,root):
        nonlocal opened
        assert port==443 and root and timeout>0 and not opened
        opened=True
        packet.clear()
        reading.clear()
        return 101
    def close(sock,*_):
        nonlocal opened
        assert sock==101 and opened
        opened=False
    def write(sock,p,n,timeout):
        assert sock==101 and opened and n and timeout
        packet.extend(u.mem_read(p,n))
        return 0
    def route():
        nonlocal recording_id
        header,body=bytes(packet).split(b'\r\n\r\n',1)
        method,path,version=header.split(b'\r\n',1)[0].split()
        assert version==b'HTTP/1.1'
        assert int(re.search(br'Content-Length: ([0-9]+)',header)[1])==len(body)
        assert b'Authorization: Bearer offline-fixture-for-transfer-only' in header
        if path.endswith(b'/config'):
            assert method==b'GET' and not body
            history.append('config')
            return settings
        if path.endswith(b'/negotiate'):
            assert method==b'POST'
            capabilities=json.loads(body)
            assert capabilities['pipelines']==[pipe]
            assert capabilities['audio_formats'][0]['sample_rate_hz']==16000
            history.append('negotiate')
            return dict(config_revision=revision,pipelines={pipe:selected})
        if path.endswith(b'/requests'):
            assert method==b'POST' and b'multipart/form-data' in header
            history.append('post')
            assert b'config_revision"\r\n\r\n12345678901\r\n' in body
            assert body.count(b'\r\nContent-Type: audio/ogg')==1
            boundary=header.split(b'boundary=',1)[1].split(b'\r\n',1)[0]
            part=body.split(b'Content-Type: audio/ogg\r\n\r\n',1)[1]
            assert part==fixture+b'\r\n--'+boundary+b'--\r\n'
            recording_id=re.search(br'request_id"\r\n\r\n(r_[0-9a-f]{16})\r\n',body)[1]
            # The server accepted this job but the simulated response was lost.
            return None
        assert method==b'GET' and not body
        assert path.endswith(b'/requests/'+recording_id)
        history.append('lookup')
        return dict(request_id=recording_id.decode(),device_id='unrelated' if bad_receipt else name.decode(),
                    status='queued',status_revision=1,pipeline=pipe,media_type='audio',media_count=1,
                    file_bytes=len(fixture),primary_scheme_id=scheme['scheme_id'],results=[dict(scheme,pipeline=pipe)])

    def read(sock,p,n,timeout):
        assert sock==101 and opened and timeout
        if not reading:
            data=route()
            if data is None:return 0
            value=json.dumps({'code':200,'data':data},separators=(',',':')).encode()
            if history[-1]=='negotiate':
                reading.extend(b'HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n')
                for block in (value[:16],value[16:]):
                    reading.extend(b'%x\r\n'%len(block)+block+b'\r\n')
                reading.extend(b'0\r\n\r\n')
            else:
                reading.extend(b'HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n'%len(value)+value)
        take=min(n,len(reading),29)
        u.mem_write(p,bytes(reading[:take]))
        del reading[:take]
        return take
    install('rec_progress',lambda amount,*_:progress.append(amount))
    for op,fn in dict(open=connect,close=close,read=read,write=write).items():
        install('xt_stream_'+op,fn)
    def run(expected):
        result=call('rec_upload',store)
        assert result==expected,(history,result,expected)
        assert not opened and not reading
        if result:
            assert bytes(files['hmr.opus'])==fixture
    run(5) # quota exhausted
    assert history==['config'] and 'hmr_send.dat' not in files
    settings['usage']['used']=1
    run(6) # request sent, receipt lost
    assert history==['config','config','negotiate','post']
    assert progress[0]==0 and progress[-1]==100
    assert files['hmr_send.dat']
    run(7) # unrelated receipt cannot retire the local recording
    assert history[-1]=='lookup' and files['hmr_send.dat']
    bad_receipt=False
    run(0)
    assert history==['config','config','negotiate','post','lookup','lookup']
    assert not files
    u.mem_write(sym['s_rec_service'],b'\0')
    print('ARM simulated recorder transfer, quota, multipart Ogg, timeout, receipt and cleanup OK',flush=True)
