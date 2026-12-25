"""Verify the BK downloader can stage an image without overlapping user data."""
import csv
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class StagingLayout(unittest.TestCase):
    def test_both_boards_preserve_user_and_factory_data(self):
        legacy = list(ROOT.glob('firmware/beken/bk7258/*/partitions/bk7258/auto_partitions.csv'))
        self.assertEqual(legacy, [])
        boards = [ROOT / 'firmware/beken/app/partitions/bk7258/auto_partitions.csv']
        self.assertEqual(len(boards), 1)
        for board in boards:
            offset = 0
            spans = {}
            for name, start, size, kind, read, write in csv.reader(
                    line for line in board.read_text().splitlines() if line and not line.startswith('#')):
                first = int(start, 0) if start else offset
                self.assertGreaterEqual(first, offset)
                offset = first + int(size[:-1]) * 1024
                spans[name] = (first, offset, kind, write)
            self.assertEqual(spans.get('ota'), (0x59c000, 0x7fa000, 'data', 'TRUE'))
            self.assertEqual(spans['usr_config'][0], 0x58d000)
            self.assertEqual(spans['easyflash'][0], 0x7fa000)
            self.assertEqual(offset, 0x800000)


if __name__ == '__main__':
    unittest.main()
