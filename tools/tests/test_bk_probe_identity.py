"""Check the board identity emitted by the production BK7258 serial probe."""
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

class ProbeIdentity(unittest.TestCase):
    def test_serial_identity_matches_selected_board(self):
        project = ROOT / 'firmware/beken/bk7258/lckfb-bk7258-xiaotai/ap'
        board = re.search(r'set\(XIAOTAI_BOARD_ID "([^"]+)"\)',(project/'CMakeLists.txt').read_text())[1]
        source = (project/'tirtc_bk_probe.c').read_text()
        start = source.index('BK_LOG_RAW("\\"identity')
        fragment = source[start:source.index(');',start)+2]
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            (p/'probe.c').write_text('#include <stdio.h>\n#define BK_LOG_RAW printf\n'
                f'#define XIAOTAI_BOARD_ID "{board}"\n'
                '#define SDK_VERSION ""\n#define SDK_REVISION ""\n#define BOARD_CONFIG_SHA256 ""\n'
                '#define TIRTC_BK_SOC "BK7258"\n#define sys_drv_get_chip_id() 0\n'
                'int main(void){'+fragment+'}')
            subprocess.run(['cc',str(p/'probe.c'),'-o',str(p/'probe')],check=True)
            text = subprocess.check_output([str(p/'probe')],text=True)
            identity = json.loads('{' + text.rstrip(',') + '}')['identity']
        manifest = json.loads((ROOT/'boards/lckfb/bk7258/board.json').read_text())
        self.assertEqual(identity['board_model'],manifest['id'])

if __name__ == '__main__':
    unittest.main()
