"""Replay CSI stream-on format negotiation on the Waveshare P4 rev 1.3."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
DRIVER = ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/components/espressif__esp_video/src/device/esp_video_csi_device.c"


class CsiCaptureFormat(unittest.TestCase):
    def test_rev1_bridge_receives_isp_output(self):
        start = DRIVER.read_text().split("static esp_err_t csi_video_start(", 1)[1]
        config = start.split("esp_cam_new_csi_ctlr", 1)[0]
        fields = re.findall(r"\.(?:input|output)_data_color_type\s*=\s*[^,]+,", config)
        self.assertEqual(len(fields), 2)
        source = """
struct state { int in_color, out_color, bypass_isp; };
struct video { struct state state; };
struct bridge { int input_data_color_type, output_data_color_type; };
enum { RAW10, YUV420, RGB565 };

static int stream_on(struct video *csi_video)
{
    struct bridge csi = { FIELDS };
    /* Rev 1.3 accepts passthrough only. DMA uses the final pixel format. */
    return csi.input_data_color_type == csi.output_data_color_type &&
           csi.output_data_color_type == csi_video->state.out_color;
}
int main(void)
{
    struct video cases[] = {{{RAW10,YUV420,0}}, {{RAW10,RGB565,0}}, {{RAW10,RAW10,1}}};
    for (unsigned i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i)
        if (!stream_on(&cases[i])) return 1;
    return 0;
}
""".replace("FIELDS", "\n".join(fields))
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "stream-on"
            subprocess.run(["cc", "-x", "c", "-", "-o", str(exe)], input=source, text=True, check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
