"""Validate first-flash and update slots for the 2.x ESP applications."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


def bring_up_projects():
    """Project directories of boards whose manifest says status bring-up."""
    found = set()
    for manifest in (ROOT/'boards').glob('*/*/board.json'):
        data = json.loads(manifest.read_text(encoding='utf-8'))
        if data.get('status') == 'bring-up':
            found.add((ROOT/data['project_dir']).resolve())
    return found


class EspLayout(unittest.TestCase):
    def test_usb_install_and_two_slot_rollback(self):
        projects = Path(__file__).resolve().parents[2]/'firmware/esp-idf'
        for csv in projects.glob('esp32*/*/partitions.csv'):
            with self.subTest(project=csv.parent.name):
                slots = {}
                for line in csv.read_text(encoding='utf-8').splitlines():
                    if line.strip() and not line.startswith('#'):
                        name, kind, subtype, offset, size, *_ = map(str.strip, line.split(','))
                        slots[name] = (kind,subtype,int(offset,0),int(size,0))
                config = (csv.parent/'sdkconfig.defaults').read_text(encoding='utf-8')
                if any(slot[:2] == ('app','test') for slot in slots.values()):
                    # Board-owned recovery layout (ESP-Mosaico): the factory system
                    # keeps its test slot and installs the app into the single
                    # ota_0 slot; recovery is that system, not a second app slot,
                    # so there is nothing to roll back to.
                    apps = sorted(s[1] for s in slots.values() if s[0] == 'app' and s[1] != 'test')
                    self.assertEqual(apps, ['ota_0'])
                    self.assertGreaterEqual(next(s[3] for s in slots.values() if s[:2] == ('app','ota_0')), 0x700000)
                    self.assertIn(('data','ota'), [s[:2] for s in slots.values()])
                    self.assertNotIn('CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y', config)
                    continue
                if (any(slot[:2] == ('app','factory') for slot in slots.values())
                        and not any(slot[:2] == ('data','ota') for slot in slots.values())):
                    # A bring-up build that keeps the layout already on the board
                    # (Waveshare P4: one factory slot at 0x10000 with nvs below
                    # it), so that writing the app alone leaves settings, Wi-Fi
                    # and binding in place. Releases still need the two slots.
                    self.assertIn(csv.parent.resolve(), bring_up_projects())
                    apps = [s for s in slots.values() if s[0] == 'app']
                    self.assertEqual([s[1] for s in apps], ['factory'])
                    self.assertGreaterEqual(apps[0][3], 0x700000)
                    self.assertLessEqual(sum(slots['nvs'][2:]), apps[0][2])
                    self.assertNotIn('CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y', config)
                    continue
                self.assertIn('CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y', config)
                for n in ('ota_0','ota_1'):
                    self.assertEqual(slots[n][:2], ('app',n))
                    self.assertGreaterEqual(slots[n][3], 0x700000)
                if 'esp32s3' in csv.parts:
                    self.assertNotIn('factory',slots)
                    self.assertEqual(slots['nvs'][2:], (0x9000,0x6000))
                    self.assertEqual(slots['phy_init'][2:], (0xf000,0x1000))
                    self.assertEqual(slots['otadata'][:2], ('data','ota'))
                    self.assertEqual(slots['otadata'][3],0x2000)
                    end = 0
                    for _,_,offset,size in sorted(slots.values(),key=lambda p:p[2]):
                        self.assertGreaterEqual(offset,end)
                        end = offset+size
                    self.assertLessEqual(end,16*1024*1024)


if __name__ == '__main__':
    unittest.main()
