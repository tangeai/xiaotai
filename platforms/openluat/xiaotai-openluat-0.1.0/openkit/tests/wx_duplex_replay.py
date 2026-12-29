"""Cooperative ARM audio/video replay using an entirely synthetic endpoint.

Usage: python -B wx_duplex_replay.py <work/FW> <app-version>
Runs the linked application with its actual audio queues, video worker and
session ownership. The RTOS clock, network, microphone, camera, decoder and
LCD consumer are simulated. This is a logic check, not a device FPS test.
"""
import hashlib
import json
import struct
import sys


def scenario(ui, audio, video, epoch, periods, with_video):
    # One period of 16 synthetic A-law packets spans 640 ms.
    delays=(0,3,1,4,2,6,0,0,2,2,0,8,0,0,0,4)
    assert sum(delays)==2*len(delays)
    blocks=periods*32+1
    video_times=[]
    received=bytearray()
    incoming=next_due=0
    max_depth=0
    before=ui.now
    audio.start(epoch,with_video)
    if with_video:
        video.start(epoch)
    camera=True
    injected=0
    blocked=remote_quiet=slow_lcd=paused=0
    source_gaps=[]
    for i in range(blocks):
        audio.capture()
        max_depth=max(max_depth,len(audio.jobs))
        if i%5 in (0,2):
            audio.pump()
        while next_due<=i and incoming<periods*16:
            chunk=bytes(((epoch+incoming*31+j*29)&255) for j in range(320))
            stamp=before+40*incoming
            if incoming%7==0:
                audio.inject(epoch-1,stamp,bytes([0x55])*320)
            audio.inject(epoch,stamp,chunk)
            received.extend(chunk)
            next_due+=delays[incoming%len(delays)]
            incoming+=1
        for j in range(4):
            audio.tick(5)
            if not with_video:
                continue
            t=ui.now-before
            assert t==20*i+5*(j+1)
            want=not (20000<=t<24000)
            if camera!=want:
                camera=want
                video.camera(camera)
            # Irregular delivery including a one-second hole on the remote
            # link. An uplink backlog must never suspend receive or audio.
            phase=(t//5)%40
            quiet=44000<=t<45000
            waiting=71000<=t<71350
            congested=(10000<=t<12000 or 32000<=t<34000 or 64000<=t<66000)
            if phase in (0,3,27) and not quiet:
                if injected%47==0:
                    video.inject(mode='stale')
                video.inject()
                injected+=1
            old_tx,old_lcd=len(video.sent),len(video.drawn)
            video.step(49152 if congested else (19501 if epoch==102 else 320),waiting)
            assert len(video.sent)-old_tx in (0,1)
            assert len(video.drawn)-old_lcd in (0,1)
            if not camera or congested:
                assert old_tx==len(video.sent), ('unexpected outbound image',t)
            if waiting:
                assert old_lcd==len(video.drawn)
            if old_lcd<len(video.drawn):
                video_times.append(t)
                if congested:
                    blocked+=1
                if not camera:
                    paused+=1
            if old_tx<len(video.sent):
                if quiet:
                    remote_quiet+=1
                if waiting:
                    slow_lcd+=1

    if audio.jobs:
        audio.pump()
    result=dict(epoch=epoch,mode='video' if with_video else 'voice',
                virtual_ms=blocks*20,max_audio_queue=max_depth)
    if with_video:
        gen,tx,rx,drops=video.snapshot()
        assert (gen,tx,rx)==(epoch,len(video.sent),len(video.drawn))
        assert all(x==(320,240) for x in video.drawn)
        assert all(b-a>=70 for a,b in zip(video.sent,video.sent[1:]))
        elapsed=blocks*20
        assert 9*elapsed//1000<=tx<=12*elapsed//1000+1,(tx,elapsed)
        assert 7*elapsed//1000<=rx<=8*elapsed//1000+1,(rx,elapsed)
        def resumed(times,stop):
            return next(t for t in times if t>=stop)-stop
        if blocks*20>72000:
            assert blocked>=44 and paused>=30 and remote_quiet>=8 and slow_lcd>=2
            assert video.events.count('power')==2
            source_gaps=[resumed([t-before for t in video.sent],stop)
                         for stop in (12000,24000,34000,66000)]
            assert max(source_gaps)<120 and resumed(video_times,45000)<210
            assert resumed(video_times,71350)<155
        result.update(tx_calls=tx,rx_submissions=rx,generated_jpeg_headers=injected,
                      suppressed_or_replaced=drops,rx_during_tx_pressure=blocked,
                      rx_during_camera_off=paused,tx_during_rx_gap=remote_quiet,
                      tx_during_lcd_wait=slow_lcd,resume_times_ms=source_gaps)
        video.stop()

    audio.tick(740)
    assert incoming==periods*16 and len(audio.playback)==2*incoming,(epoch,len(audio.playback),incoming)
    assert audio.stats()==(len(audio.sent),incoming,2*incoming,0), audio.stats()
    assert sum(len(d) for _,d in audio.sent)==blocks*160
    stamp=before
    for ts,data in audio.sent:
        assert ts==stamp,(epoch,stamp,ts)
        stamp+=len(data)//8
    # Compare every reconstructed 8 kHz sample independently of the codec.
    pcm=b''.join(audio.playback)
    assert len(pcm)==4*len(received)
    assert all(actual[0]==audio.decode(encoded) for actual,encoded in
               zip(struct.iter_unpack('<2xh',pcm),received))
    result.update(up_blocks=blocks,up_packets=len(audio.sent),down_packets=incoming,
                  pcm_blocks=len(audio.playback),sample_checks=len(received),audio_drops=0)
    audio.stop(with_video)
    print('Mixed ARM session',epoch,blocks,'mic blocks',result.get('tx_calls',0),
          'TX',result.get('rx_submissions',0),'RX verified',flush=True)
    return result


def replay(ui):
    import behavior_replay
    import wx_audio_replay
    import wx_video_replay
    video_entry=behavior_replay.check(ui.m,ui.sym,ui.hook)
    audio=wx_audio_replay.check(ui)
    video=wx_video_replay.check(ui,video_entry)
    assert audio is not None and video is not None
    rounds=[scenario(ui,audio,video,*args) for args in
            ((101,8,False),(102,144,True),(103,13,False),(104,16,True))]
    report=dict(application=ui.ver,sha256=hashlib.sha256((ui.work/'dist'/ui.ver/'xiaotai-app.bin').read_bytes()).hexdigest(),
                scope='ARM emulation, one shared virtual clock, synthetic media and network. No transport, physical devices or user accounts.',
                rounds=rounds)
    output=ui.report/'wx-duplex.json'
    output.write_text(json.dumps(report,indent=2)+'\n',encoding='utf8')
    print('Wrote',output,flush=True)


if __name__=='__main__':
    if not __debug__:
        raise SystemExit('Replay requires Python assertions')
    if len(sys.argv)!=3:
        raise SystemExit(__doc__)
    import ui_replay
    replay(ui_replay)
