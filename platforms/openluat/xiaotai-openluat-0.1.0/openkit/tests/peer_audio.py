"""Run DEV and LIVE loopback through actual ARM capture/codec/TX worker/PCM.
Only routing, RTOS and external data-plane functions are test doubles.
"""
import struct


class Loop:
    def __init__(self,b):
        self.b=b
        self.call=b.call
        self.u=b.u
        self.now=b.ui
        self.sent=[]
        self.block_samples=320
        self.video=False
        self.alaw=False

    def send(self,owner,gen,sid,media,rate,reserved,ts,data):
        assert (owner,gen,sid,reserved)==(self.owner,self.gen,10,0)
        if owner==4:assert (media,rate,len(data))==(2,0,160)
        elif self.alaw:assert (media,rate,len(data))==(2,1,320)
        else:assert (media,rate)==(4,1) and 0<len(data)<=1275
        self.sent.append((ts,media,rate,data))
        return len(data)

    def test(self):
        import wx_audio_replay
        def task(*_):
            self.b.w(self.b.stack(1),0x71110001)
            return 1
        self.b.hook('vTaskDelay',lambda *_:0)
        self.b.hook('xQueueCreateCountingSemaphore',lambda *_:1)
        self.b.hook('xTaskCreate',task)
        self.b.hook('tirtc_calls_device_video_session',lambda g,*_:int(self.video and g==self.gen))
        self.b.hook('tirtc_dev_call_alaw16_tx',lambda g,*_:int(self.alaw and g==self.gen))
        self.active=self.b.heap()
        wx_audio_replay.check(self.b.ui,peers=self)
        assert self.active==self.baseline

    def feed(self,seq,frame,sid=10):
        ts,media,rate,data=frame
        addr=self.b.base
        self.u.mem_write(addr,struct.pack('<4B2I',sid,media,rate,0,ts,len(data))+data)
        self.call('calls_audio_receive',self.owner,seq,addr,addr+12)

    def controls(self,mic,sub):
        assert not self.call('calls_audio_set_session_controls',self.owner,self.gen,1,mic,sub)

    def run(self,pump,retries,playback,jobs,decode):
        def step():
            assert not self.call('calls_audio_step',self.owner,self.gen)
            if self.owner==3:self.call('capture_once',3)
            if jobs:pump()
            self.now.now+=20
        # The queue descriptor belongs to the resident service, never to
        # a session. Check the exact allocation set after every hangup.
        self.baseline=self.active.copy()
        assert list(self.baseline.values())==[8]
        scenarios=[(4,False,False),(3,False,False),(3,True,True),(4,False,False),(3,True,False)]
        for self.gen,(self.owner,self.video,self.alaw) in enumerate(scenarios,400):
            self.block_samples=160 if self.gen==403 else 320
            self.sent.clear();retries.clear();playback.clear()
            assert not jobs and not self.call('calls_audio_start',self.owner,self.gen)
            if self.owner==4:
                step()
                assert not self.sent
                self.controls(1,1)
            if self.video:assert self.call('calls_audio_set_av_focus',1)==1
            for i in range(14):step()
            frames=list(self.sent)
            assert len(frames)==14,len(frames)
            assert all(y[0]-x[0]==20 for x,y in zip(frames,frames[1:]))
            self.controls(0,1)
            self.feed(self.gen-1,frames[0])
            self.feed(self.gen,frames[0],1)
            for i in range(6):step()
            assert not playback and not retries and len(self.sent)==14
            for i,frame in enumerate(frames):
                if self.owner==4 and self.gen==403:
                    ts,typ,rate,data=frame
                    frame=(ts,typ,1,b''.join(bytes([v,v]) for v in data))
                self.feed(self.gen,frame,14 if self.gen==403 else 10)
                step()
            for i in range(20):step()
            assert len(playback)==4480//self.block_samples and len(retries)==1,(len(playback),len(retries))
            assert len(self.sent)==14
            values=struct.unpack('<4480h',b''.join(playback))
            assert max(values)-min(values)>100
            if self.owner==4 or self.alaw:
                expected=tuple(decode(octet) for f in frames for octet in f[3])
                assert (values if self.alaw else values[::2])==expected
            self.controls(1,1)
            for i in range(3):step()
            assert len(self.sent)==17
            if self.video:assert self.call('calls_audio_set_av_focus',0)==1
            assert not self.call('calls_audio_stop',self.owner,self.gen)
            assert not jobs and not self.b.byte('calls_audio.c:s_owned')
            assert self.active==self.baseline
