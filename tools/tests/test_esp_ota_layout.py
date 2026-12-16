"""Validate first-flash and update slots for the 2.x ESP applications."""
from pathlib import Path
import unittest


class EspLayout(unittest.TestCase):
    def test_usb_install_and_two_slot_rollback(self):
        projects = Path(__file__).resolve().parents[2]/'firmware/esp-idf'
        for csv in projects.glob('esp32*/*/partitions.csv'):
            with self.subTest(project=csv.parent.name):
                slots = {}
                for line in csv.read_text().splitlines():
                    if line.strip() and not line.startswith('#'):
                        name, kind, subtype, offset, size, *_ = map(str.strip, line.split(','))
                        slots[name] = (kind,subtype,int(offset,0),int(size,0))
                config = (csv.parent/'sdkconfig.defaults').read_text()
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
