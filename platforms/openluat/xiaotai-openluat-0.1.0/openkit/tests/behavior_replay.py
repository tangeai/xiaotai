"""Synthetic application tests. Run as a script with the same arguments as ui_replay.py.
No board, user files, modem, network or microphone. The ARM application and codecs
under test are loaded from the verified image; the hardware, transport, storage, clock and scheduler are simulated."""
import json,struct,math
def check(m,sym,hook):
    u=m.u
    call=m.call
    def install(name,fn):
        assert name in sym or '__wrap_'+name in sym, name
        for target in (name,'__wrap_'+name):
            if target in sym:hook(sym[target],lambda *argv:fn(*argv))
    def p32(n):
        return struct.pack('<I',n&0xffffffff)
    def number(ptr):
        return struct.unpack('<I',u.mem_read(ptr,4))[0]
    def cstr(addr):
        return bytes(u.mem_read(addr,128)).split(b'\0',1)[0].decode()
    def put(addr,text):
        u.mem_write(addr,text.encode()+b'\0')
        return addr
    def w(ptr,n):
        u.mem_write(ptr,p32(n))
    pool=0x20046000
    owned={}
    def allocate(n,*args):
        nonlocal pool
        if not n:return 0
        addr=pool
        pool+=(n+15)&~15
        assert pool<0x200dc000,('heap budget',hex(pool),n)
        owned[addr]=n
        u.mem_write(addr,bytes(n))
        return addr
    def release(ptr,*args):
        if ptr:assert owned.pop(ptr,None) is not None,('invalid free',hex(ptr))
    def resize(ptr,n,*args):
        r=allocate(n)
        if ptr:
            if r:u.mem_write(r,bytes(u.mem_read(ptr,min(owned[ptr],n))))
            release(ptr)
        return r
    for k,f in {'malloc':allocate,'calloc':lambda a,b,*_:allocate(a*b),'free':release,'realloc':resize,
                'xt_entropy':lambda p,n,*_:u.mem_write(p,b'\x1b'*n),'vTaskDelay':lambda *_:0}.items():
        if k in sym:install(k,f)
    B=0x20000000
    def message(kind,ch,obj,expected,group=0):
        event=B+0x2000
        raw=json.dumps(obj,separators=(',',':')) if isinstance(obj,dict) else obj
        node=call('cJSON_Parse',put(B+0x100,raw))
        assert node
        rc=call('calls_proto_parse_mqtt',group,put(B,kind),put(B+64,ch),node,event)
        rc=rc if rc<0x80000000 else rc-0x100000000
        assert rc==expected,(kind,rc,expected)
        result=tuple(u.mem_read(event,3))
        if expected!=1:assert not any(u.mem_read(event,2048))
        call('calls_proto_clear_event',event)
        assert not any(u.mem_read(event,2048))
        call('cJSON_Delete',node)
        return result
    for_wx={'wx_room_id':'lab-room','wx_call_id':'test-id','peer_id':'test-peer','token':'fixture'}
    for label,v in [('voice',0),('audio',0),('video',1)]:
        assert message('call_incoming','wx',dict(for_wx,wx_room_type=label),1)==(1,1,v)
    assert message('call_incoming','wx',for_wx,1,1)==(1,1,1)
    assert message('call_cancel','wx',{'wx_call_id':'test-id'},1)==(2,1,0)
    message('call_cancel','wx',{},-5602)
    message('call_incoming','wx',dict(for_wx,wx_room_type='audio',media_type='video'),-5602)
    message('call_incoming','wx',dict(for_wx,wx_room_id=''),-5602)
    message('call_incoming','wx',dict(for_wx,peer_id='x'*1152),-5602)
    message('call_incoming','wx',json.dumps(for_wx)[:-1]+',"wx_call_id":"twice"}',-5602)
    message('call_incoming','wx',for_wx,0,99)
    message('call_incoming','other',for_wx,0)
    for label,v in [('audio',0),('video',1)]:
        assert message('call_incoming','device',{'room_id':'lab','caller_id':'test','call_type':label},1)==(1,0,v)
    for kind,num in [('room_cancel',2),('callee_answered',3),('call_reject',4)]:
        assert message(kind,'device',{'room_id':'lab'},1)==(num,0,0)
    assert not owned
    print('17 incoming call / cancel / answer / reject and validation cases OK',flush=True)
    # In-memory LittleFS stand-in. Leave the real application FS mapping in place.
    files={};handles={};state={'short_write':False,'avail':1024000,'serial':0x4000}
    def handle(name,mode,*_):
        name=cstr(name);mode=cstr(mode)
        assert mode in ('r','rb','r+','wb','w','a','ab')
        if mode[0]=='r' and name not in files:return 0
        if name not in files or mode[0]=='w':files[name]=bytearray()
        state['serial']+=1
        handles[state['serial']]=[name,len(files[name]) if mode[0]=='a' else 0]
        return state['serial']
    def read(fd,dst,n,*_):
        name,pos=handles[fd]
        part=files[name][pos:pos+n]
        if part:u.mem_write(dst,bytes(part))
        handles[fd][1]+=len(part)
        return len(part)
    def write(fd,src,n,*_):
        name,pos=handles[fd]
        if state['short_write']:
            n//=2
            state['short_write']=False
        files[name][pos:pos+n]=bytes(u.mem_read(src,n))
        handles[fd][1]+=n
        return n
    def seek(fd,pos,whence,*_):
        assert whence==0
        handles[fd][1]=pos
        return pos
    def truncate(fd,n,*_):
        del files[handles[fd][0]][n:]
        return 0
    def rename(a,b,*_):
        a=cstr(a);b=cstr(b)
        if a not in files:return -2
        files[b]=files.pop(a)
        return 0
    def stat(name,ptr,*_):
        name=cstr(name)
        if name not in files:return -2
        w(ptr,len(files[name]))
        return 0
    def drop(p,*_):
        if cstr(p) not in files:return -2
        del files[cstr(p)]
        return 0
    def info(total,free,*_):
        w(total,1048576);w(free,state['avail'])
    for op,fn in dict(open=handle,close=lambda fd,*_:0 if handles.pop(fd) else -1,stat=stat,info=info,
        read=read,write=write,seek=seek,resize=truncate,sync=lambda *_:0,rename=rename,remove=drop).items():
        install('xt_store_'+op,fn)
    # Generate actual 20 ms Opus packets using the application's Cortex-M code.
    store=B+0x5000;remount=B+0x6800;owner=B+0x8800;batch=B+0x8c00
    pcm=B+0x9800;encoded=B+0xa000;error=B+0xa100
    u.mem_write(owner,bytes(range(1,17)))
    assert call('rec_scan',store,owner)==1
    assert not call('rec_files_exist')
    state['avail']=400000
    assert not call('rec_begin_store',store)
    state['avail']=1024000
    assert call('rec_begin_store',store)
    enc=call('opus_encoder_create',16000,1,2048,error)
    assert enc and not number(error)
    for code,value in [(4002,16000),(4006,0),(4016,0),(4024,3001),(4010,0)]:
        assert call('opus_encoder_ctl',enc,code,value)==0
    u.mem_write(pcm,struct.pack('<320h',*[int(2100*math.sin(k*2*math.pi/32)) for k in range(320)]))
    packets=[]
    for _ in range(4):
        assert call('opus_encode',enc,pcm,320,encoded,40)==40
        packets.append(bytes(u.mem_read(encoded,40)))
    call('opus_encoder_destroy',enc)
    for first,count in [(0,25),(25,26)]:
        data=b''.join(packets[i%4] for i in range(first,first+count+1))
        u.mem_write(batch,struct.pack('<HH',first,count)+data)
        if first>0:
            state['short_write']=True
            assert not call('rec_write_batch',store,batch)
        assert call('rec_write_batch',store,batch)
    assert call('rec_files_exist')
    assert not handles
    assert call('rec_scan',remount,owner)
    expected=call('rec_stream_size',51)
    assert call('rec_recording_bytes',remount)==expected>2000
    state['avail']=410000
    assert call('rec_finish_store',remount,0)
    assert 'hmr.opus' not in files
    state['avail']=1024000
    assert call('rec_finish_store',remount,0)
    assert not handles
    stream=files['hmr.opus']
    assert len(stream)==expected and stream.startswith(b'OggS')
    assert stream.count(b'OpusHead')==stream.count(b'OpusTags')==1
    assert call('rec_scan',store,owner)
    assert call('rec_recording_bytes',store)==expected
    import rec_transfer_replay
    rec_transfer_replay.check(m,sym,install,store,files,stream)
    assert call('rec_purge_files')
    assert not call('rec_files_exist')
    assert not handles and not files
    print('ARM Opus, space guard, short write retry, remount, Ogg length, clear OK',expected,flush=True)
    # Synthetic receipts: a partial local write must leave the last complete receipt.
    cursor=B+0xb000;readback=cursor+512;exists=readback+512;corrupt=exists+4
    u.mem_write(cursor,struct.pack('<10I',12,34,1,0,51,0,1,1,0,3)+b'lab'+bytes(65))
    assert call('rec_checkpoint',cursor)
    original=bytes(u.mem_read(cursor,108))
    w(cursor+12,51)
    state['short_write']=True
    assert not call('rec_checkpoint',cursor)
    assert call('rec_read_cursor',readback,exists,corrupt)
    assert number(exists)&255 and not number(corrupt)&255
    assert bytes(u.mem_read(readback,108))==original
    files['hmr_send.dat'][-1]^=1
    assert call('rec_read_cursor',readback,exists,corrupt)
    assert not number(exists)&255 and number(corrupt)&255
    assert call('rec_reset_checkpoint')
    assert not files and not handles
    # Preferences use two slots, a 1-second debounce and read-after-write.
    pref=B+0xc400
    assert call('tirtc_preferences_init')==1
    call('tirtc_preferences_get',pref)
    assert bytes(u.mem_read(pref,4))==bytes((8,8,1,1))
    assert call('tirtc_preferences_update',1,11,100,pref)==0xfffffffe
    assert call('tirtc_preferences_update',1,7,100,pref)==0
    call('tirtc_preferences_poll',1099)
    assert not files
    call('tirtc_preferences_poll',1100)
    assert list(files)==['tirtc_audio_a.nvm']
    assert files['tirtc_audio_a.nvm'][12:16]==bytes((8,7,1,1))
    assert call('tirtc_preferences_update',3,0,1200,pref)==0
    call('tirtc_preferences_poll',2201)
    assert files['tirtc_audio_b.nvm'][12:16]==bytes((8,7,1,0))
    assert not handles
    print('Receipts, CRC, interrupted save, audio levels, mute, debounce and alternating slots OK',flush=True)
    for text,good in [('{"name":"lab","members":[]}',1),('{"x":"[","v":"}"}',1),
        ('{"x":2}garbage',0),('['*17+']'*17,0),('[]\0[]',0),('{"unfinished":',0)]:
        obj=call('room_parse_json',put(B,text),len(text))
        assert bool(obj)==bool(good)
        if obj:call('cJSON_Delete',obj)
    # Exercise real video ownership state, no worker thread, modem or capture.
    tasks=[]
    from native_test import UC_ARM_REG_SP
    def task_create(entry,*_):
        dst=number(u.reg_read(UC_ARM_REG_SP)+4)
        w(dst,0x71110001)
        tasks.append(entry)
        return 1
    install('xQueueCreateCountingSemaphore',lambda *_:1)
    install('xTaskCreate',task_create)
    assert call('tirtc_video_start_service')==0
    assert call('tirtc_video_start_service')==0 and len(tasks)==1
    assert call('tirtc_video_start',2,0,1,1)!=0
    assert call('tirtc_video_start',2,63,1,1)==0
    assert call('tirtc_video_start',2,63,1,1)==0
    assert call('tirtc_video_start_live',64,1)!=0
    assert call('tirtc_video_is_stopped',64)
    call('tirtc_video_stop',64)
    assert call('tirtc_video_set_enabled',63,0)==0
    assert call('tirtc_video_set_enabled',63,1)==0
    assert call('tirtc_video_set_enabled',62,0)!=0
    call('tirtc_video_stop',63)
    assert call('tirtc_video_set_enabled',63,1)!=0
    print('Room JSON validation, exclusive video ownership, stale stop and camera toggle OK',flush=True)
    return tasks[0]
if __name__=='__main__':
    import ui_replay as ui
    video_entry=check(ui.m,ui.sym,ui.hook)
    import wx_audio_replay
    wx_audio_replay.check(ui)
    import wx_video_replay
    wx_video_replay.check(ui,video_entry)
