"""Execute the actual portable core; no device or TiRTC service is simulated as real."""
from pathlib import Path
import subprocess
import tempfile
import unittest
import sys

sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from aquarium.assets import basic, encode, decode, load_json
from aquarium.host_replay import NativeDemo
from test_s3_product_regressions import function, run_c
import test_s3_voip_audio as voip_audio
import json

ROOT=Path(__file__).resolve().parents[2]

class AquariumCoreTest(unittest.TestCase):
    def test_portable_core(self):
        with tempfile.TemporaryDirectory() as directory:
            binary=Path(directory)/'aquarium'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                '-I',str(ROOT/'product/include'),str(ROOT/'product/src/xiaotai_aquarium.c'),
                str(ROOT/'product/tests/test_aquarium.c'),'-o',str(binary)],check=True)
            subprocess.run([str(binary)],check=True)

    def test_growth_and_speech_contract(self):
        run_c((ROOT/'product/tests/test_aquarium_progress.c').read_text(),
              include_dirs=[ROOT/'product/include',
                            ROOT/'platforms/esp-idf/components/starter_media_common/include'],
              sources=[ROOT/'product/src/xiaotai_aquarium.c'])

    def test_real_native_core_pair_and_persistent_layouts(self):
        with tempfile.TemporaryDirectory() as directory:
            host=basic('host-fish',11);guest=basic('guest-fish',22)
            guest['background']=0x34224f
            hp=Path(directory)/'host.aqs';gp=Path(directory)/'guest.aqs'
            hp.write_bytes(encode(host));gp.write_bytes(encode(guest))
            demo=NativeDemo(directory,[hp,gp])
            try:
                state=demo.action('request')
                self.assertEqual([n['phase'] for n in state['nodes']],[2,1])
                self.assertEqual([n['fishCount'] for n in state['nodes']],[1,1])
                state=demo.action('accept')
                self.assertEqual([n['fishCount'] for n in state['nodes']],[2,2])
                self.assertEqual(state['nodes'][0]['sceneHex'],state['nodes'][1]['sceneHex'])
                self.assertTrue(all(not n['mic'] for n in state['nodes']))
                self.assertIn('主人',state['nodes'][1]['svg']);self.assertIn('客人',state['nodes'][1]['svg'])
                demo.action('guest-mic')
                for _ in range(50): state=demo.action('tick')
                self.assertGreater(state['mockAudioFrames'],0)
                self.assertTrue(all(n['phase']==4 for n in state['nodes']))
                state=demo.action('feed');self.assertEqual(state['nodes'][0]['feedCount'],1)
                for action in ('return','drop','delete'):
                    if action!='return': demo.action('request');demo.action('accept')
                    state=demo.action(action)
                    self.assertEqual([n['phase'] for n in state['nodes']],[0,0])
                    self.assertEqual(decode(bytes.fromhex(state['nodes'][1]['sceneHex'])),guest)
                    self.assertTrue(all(not n['mic'] for n in state['nodes']))
                self.assertEqual(decode(gp.read_bytes()),guest)
                demo.action('request');state=demo.action('return')
                self.assertEqual([n['phase'] for n in state['nodes']],[0,0])
                demo.action('request');state=demo.action('reject')
                self.assertEqual([n['phase'] for n in state['nodes']],[0,0])
            finally: demo.close()

    def test_share_file_roundtrip_and_reject_executable_or_oversized_data(self):
        scene=basic();self.assertEqual(decode(encode(scene)),scene)
        raw=encode(scene)
        for n in range(len(raw)): self.assertRaises(ValueError,decode,raw[:n])
        for value in (dict(scene,script='open microphone'),dict(scene,url='file:///etc/passwd'),dict(scene,elements=[scene['elements'][0]]*17)):
            self.assertRaises(ValueError,encode,value)
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'scene.json';p.write_text(json.dumps(scene))
            self.assertEqual(encode(load_json(p)),raw)
            p.write_text('{"schemaVersion":1,"schemaVersion":1}')
            self.assertRaises(ValueError,load_json,p)
            p.write_text('['*20+']'*20);self.assertRaises(ValueError,load_json,p)

    def test_production_esp_command_and_audio_seams_share_connection(self):
        # Production wrapper bodies, SDK fakes: evidence of adapter routing only,
        # not an actual TiRTC session, acoustic quality, or network QoS.
        source=voip_audio.TIRTC.read_text()
        code=voip_audio.S3VoipAudio().code().replace('return 0;\n}\nstatic int TiRtcSubscribeAudio',
                                          'return 160;\n}\nstatic int TiRtcSubscribeAudio')
        code+='''
#define TIRTC_E_INVALID_HANDLE -22
static unsigned commands;
static int TiRtcSendCommand(void *c,uint32_t cmd,const void*d,uint32_t n){
 assert(c==(void*)1 && cmd==0x18000 && d && n==4);commands++;return (int)n;
}
'''
        code+=function(source,'starter_tirtc_send_command')+function(source,'starter_tirtc_send_alaw')
        code+='''
int main(void){
 current_mode=STARTER_TIRTC_CALL;expected=10;s_audio_subscribed=true;
 for(unsigned i=0;i<1000;i++){
  assert(starter_tirtc_send_command(0x18000,"data",4)==4);
  assert(starter_tirtc_send_alaw(20,"audio",160)==160);
 }
 assert(commands==1000);s_audio_subscribed=false;
 assert(starter_tirtc_send_alaw(20,"audio",160)==TIRTC_E_BUSY);
 assert(starter_tirtc_send_command(0x18000,"data",4)==4);
 s_connection=0;assert(starter_tirtc_send_command(0x18000,"data",4)==TIRTC_E_INVALID_HANDLE);
 assert(starter_tirtc_send_alaw(20,"audio",160)==TIRTC_E_INVALID_PARAMETER);
}
'''
        run_c(code)

if __name__=='__main__':
    unittest.main()
