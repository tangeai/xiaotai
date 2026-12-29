"""Offline checks for the cadence report. Run via python -B test_wx_cadence.py."""
import unittest
from tempfile import TemporaryDirectory
from pathlib import Path
from wx_cadence import digest

class TestCadence(unittest.TestCase):
    def sample(self,delta=36,cut=False,wrong=False,broken=False,partial=False):
        with TemporaryDirectory() as path:
            d=Path(path)
            pre=['[XT] app.0.6.66 0']
            post=[]
            def extend(out,**kv):
                out.extend('[XT] live.video.'+k+' '+str(v) for k,v in kv.items())
            if not cut:extend(pre,owner=2,target=12 if not wrong else 15,rx_target=8)
            for t,tx,rx,lcd in ((0xfffffe00,33,22,21),(2488,33+delta,46,45)):
                data=dict(tx=tx,rx=rx,lcd=lcd+100,at=t,byte_count=tx*5000,screen=lcd,
                          q_now=15,queue_now=0,tx_skip=0)
                data['in']=rx+11
                extend(pre if tx==33 else post,**data)
            extend(post,ms=6000,cam_ms=5750,send_calls=69,send_error=0,dec_calls=46,dec_ok=46,shown=45,
                   pre_skip=0,enc_error=0,tx_skip=0,enc_ok=63 if broken else 69,bytes=345000,
                   received_bytes=570000,jpeg_count=69,jpeg_sum=345000,jpeg_in_band=60)
            if not partial:extend(post,stop=0)
            f=d/'one';g=d/'two'
            f.write_text('\n'.join(pre)+'\n',encoding='utf8')
            g.write_text('\n'.join(post)+'\n',encoding='utf8')
            return digest([f,g])
    def test_split_wrap_and_lcd(self):
        w=self.sample()['windows'][0]
        self.assertEqual(w['submitted_mean_bytes'],5000)
        self.assertEqual(w['theoretical_12fps_payload_kbps'],480)
        self.assertEqual(w['rates']['tx_cadence']['fps'],11.5)
        self.assertEqual(w['rates']['tx_camera_on']['fps'],12)
        self.assertEqual(w['rates']['display_cadence']['fps'],7.5)
        self.assertIsNone(w['rates']['peer_cadence'])
        steady=w['after_first_snapshot']
        self.assertEqual(steady['sampled_ms'],3000)
        self.assertEqual(steady['screen_fps']['weighted_mean'],8)
        self.assertEqual(steady['tx_fps']['weighted_mean'],12)
    def test_starts_and_ends(self):
        self.assertEqual(self.sample(partial=True)['windows'],[])
        self.assertEqual(self.sample(cut=True)['windows'][0]['targets_inferred_from_profile'],['target','rx_target'])
    def test_wrong_profile(self):
        with self.assertRaises(ValueError):self.sample(wrong=True)
    def test_reject_false_averages(self):
        with self.assertRaises(ValueError):self.sample(broken=True)
        with self.assertRaises(ValueError):self.sample(delta=-2)
if __name__=='__main__':
    unittest.main()
