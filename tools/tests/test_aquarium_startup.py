"""Exercise the ESP adapter's actual checkpoint startup function."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile
import unittest

from test_s3_product_regressions import function

ROOT = Path(__file__).resolve().parents[2]
BOARD_SRC = ROOT / "platforms/esp-idf/components/starter_product/src"


class CheckpointStartup(unittest.TestCase):
    def test_reduced_budget_and_stage_witness(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            source = BOARD_SRC / "starter_script_checkpoint_startup.inc"
            if source.exists():
                code = source.read_text()
            else:
                code = function((BOARD_SRC / "starter_script_app.c").read_text(), "prepare_checkpoint_pair")
            (work / "startup-production.inc").write_text(code)
            replay = work / "replay"
            subprocess.run([*shlex.split(os.environ.get("CC","cc")), "-std=c11",
                            "-I" + str(ROOT / "product/include"), "-I" + temp,
                            ROOT / "tools/tests/test_aquarium_startup.c", "-o", replay], check=True)
            subprocess.run([replay], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
