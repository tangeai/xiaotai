"""ACE86S capability JSON and the corresponding TiRTC subscription boundary."""
import json
import re
import subprocess
import tempfile
import unittest
from pathlib import Path
from string import Template

from test_s3_product_regressions import ROOT, function, run_c

SRC = ROOT / 'platforms/byle/runtime/src'
BOARD = ROOT / 'firmware/byle/br28/ace86s-xiaotai'


def device_profile(disabled=False):
    # Use the real generated header template, including the integer build counter.
    script = (BOARD / 'tools/build.sh').read_text()
    header = script.split('xiaotai_build_identity.h" <<EOF\n', 1)[1].split('\nEOF', 1)[0]
    header = Template(header).substitute(git_sha='abc1234', build_number=37,
                                         XIAOTAI_PROFILE_ID=209, version='1.2.3')
    client = (SRC / 'xiaotai_platform_client.c').read_text()
    declaration = client[client.index('static const char s_device_profile[]'):
                         client.index('static bool copy_json_string')]
    with tempfile.TemporaryDirectory() as work:
        binary = Path(work) / 'profile'
        source = (header + '\n#include <stdio.h>\n' + declaration +
                  'int main(void) { puts(s_device_profile); return 0; }\n')
        subprocess.run(['cc', '-std=c11', '-Werror', '-x', 'c',
                        f'-DXIAOTAI_DISABLE_DEVICE_CALL={int(disabled)}',
                        '-', '-o', str(binary)], input=source, text=True, check=True)
        return json.loads(subprocess.check_output([binary]))


class ByleDeviceProfile(unittest.TestCase):
    def test_identity_and_audio_directions(self):
        body = device_profile()
        board = json.loads((ROOT / 'boards/byle/ace86s-baseboard-v3/board.json').read_text())
        self.assertEqual(body['hardware'], {'chip_model': 'JL701N', 'board_model': board['id']})
        self.assertEqual(body['firmware_family'], 'xiaotai')
        self.assertEqual(body['firmware_version'], '1.2.3')
        self.assertIs(type(body['build_number']), int)
        self.assertEqual(body['build_number'], 37)
        audio = dict(audio_rate=8000, audio_channels=1, no_video=True)
        streams = dict(audio, up_audio_mt=['alaw'], down_audio_mt=['alaw'],
                       up_video_mt=[], down_video_mt=[])
        self.assertEqual(body['profiles'], {
            'stream': dict(streams, up_audio_streamid=10, down_audio_streamid=14),
            'call': streams,
            'voip': dict(audio, up_audio_mt='alaw', down_audio_mt='alaw',
                         up_video_mt='none', down_video_mt='none', calling_timeout_sec=30),
        })

    def test_disabled_call_clears_previous_capability(self):
        self.assertEqual(device_profile(disabled=True)['profiles']['call'], {})

    def test_reject_video_before_registering_a_viewer(self):
        rtc = (SRC / 'xiaotai_tirtc.c').read_text()
        # A stale H5 client can still request stream 11 after an upgrade.
        callback = re.search(r'\.on_subscribe_video\s*=\s*(\w+)', rtc)[1]
        self.assertEqual(callback, 'on_subscribe_video')
        run_c('#include <stdint.h>\ntypedef void *tirtc_conn_t;\n' +
              function(rtc, callback) + r'''
int main(void) {
    return on_subscribe_video((void *)1, 11) >= 0 ||
           on_subscribe_video((void *)1, 0) >= 0;
}
''')


if __name__ == '__main__':
    unittest.main()
