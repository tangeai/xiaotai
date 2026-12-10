"""Replay aquarium and AI admission through production ESP functions."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import unittest

from test_s3_product_regressions import function

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

runtime_dir = ROOT / "platforms/esp-idf/components/starter_runtime/src"
runtime = (runtime_dir / "starter_runtime.c").read_text()
aqua = (runtime_dir / "starter_aquarium.inc").read_text()
ui = (ROOT / "platforms/esp-idf/components/starter_product/src/starter_aquarium_ui.inc").read_text()
product = (ROOT / "platforms/esp-idf/components/starter_product/src/starter_product.c").read_text()

def extract(source, names):
    return "\n".join(function(source, name) for name in names.split())

code = (HERE / "aquarium_ai_admission_fixture.c").read_text()
for macro in ("CALL_PENDING_TIMEOUT_MS", "CALL_CONNECT_TIMEOUT_MS"):
    value = re.search(rf"^#define {macro} .+$", runtime, re.MULTILINE).group()
    code = re.sub(rf"^#define {macro} .+$", value, code, flags=re.MULTILINE)
insertions = [
    extract(runtime, "session_state session_generation session_incoming_pending arm_session_timeout reset_call_media_state finish_session call_cleanup_response schedule_call_cleanup service_call_cleanup finish_call_session copy_json_string call_signal_matches_room response_ok"),
    extract(aqua, "aqua_contact_index aqua_room_id_valid aqua_room_seen aqua_remember_room aqua_trusted_utc_ms aqua_mic"),
    aqua[aqua.index("typedef enum { AQUA_CALL_NORMAL"):aqua.index("static bool aqua_pending_room_matches")],
    extract(aqua, "aqua_pending_room_matches aqua_pending_matches") +
    aqua[aqua.index("static portMUX_TYPE s_aqua_view_lock"):
         aqua.rfind("#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY", 0, aqua.index("static void aqua_save_task"))],
    extract(runtime, "preempt_for_call begin_call_common dial_contact accept_call reject_or_hangup_call begin_ai_session begin_aquarium_ai end_ai_session end_aquarium_ai handle_call_http handle_platform_signal product_set_caption"),
    extract(aqua, "aqua_action aqua_voice_only_due aqua_tick"),
    ui[ui.index("    bool pending=aqua_has_approval"):ui.index("    set_object_visible(s_aqua_contacts,home);")],
    product[product.index("    if (ai_now && s_page == PAGE_AQUARIUM"):
            product.index("    const bool aquarium_call = aqua_shows_standard_call")],
    extract(aqua, "starter_runtime_aquarium_snapshot"),
    extract(runtime, "handle_main_key starter_runtime_ai_start_from_wake starter_runtime_aquarium_ai_start starter_runtime_aquarium_ai_stop starter_runtime_aquarium_ai_owner starter_runtime_aquarium_ai_feedback starter_runtime_aquarium_caption"),
    extract(ui, "aqua_has_approval"),
]
for number, snippet in enumerate(insertions):
    code = code.replace(f"/* INSERT {number} */", snippet)

cjson = Path(os.environ.get("XIAOTAI_TEST_CJSON", ROOT /
    "firmware/esp-idf/esp32s3/m5stack-cores3-lite/managed_components/espressif__cjson/cJSON"))
class AquariumAiAdmission(unittest.TestCase):
    def test_ui_posts_leave_before_ai_start(self):
        action = function(product, "on_action")
        menu = action[action.index("if (action == ACTION_AI)"):action.index("} else if (action>=ACTION_AQUARIUM")]
        self.assertLess(menu.index("s_page = PAGE_AI_CHAT"), menu.index("starter_runtime_ai_start()"))
        self.assertLess(menu.index("starter_runtime_aquarium_foreground(false)"),
                        menu.index("starter_runtime_ai_start()"))
        voice = function(product, "handle_voice_result")
        for start, end in (("case STARTER_VOICE_INTENT_WAKE_ONLY:", "case STARTER_VOICE_INTENT_REST:"),
                           ("case STARTER_VOICE_INTENT_START_AI_CHAT:", "    default:")):
            entry = voice[voice.index(start):]
            entry = entry[:entry.index(end)]
            self.assertLess(entry.index("starter_runtime_aquarium_foreground(false)"),
                            entry.index("starter_runtime_ai_start"))

    def test_admission(self):
        if "XIAOTAI_TEST_CJSON" in os.environ:
            self.assertTrue((cjson / "cJSON.c").is_file(), cjson)
        cjson_options = (["-I", str(cjson), str(cjson / "cJSON.c")]
                         if (cjson / "cJSON.c").is_file()
                         else ["-I/usr/include/cjson", "-lcjson"])
        with tempfile.TemporaryDirectory() as tmp:
            main = Path(tmp) / "replay.c"
            binary = main.with_suffix("")
            main.write_text(code)
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-Wall", "-Werror", "-Wno-unused-function",
                "-Wno-unused-variable", "-Wno-unused-but-set-variable",
                "-I", str(ROOT / "product/include"), str(main),
                str(ROOT / "product/src/xiaotai_runtime.c"),
                str(ROOT / "product/src/xiaotai_aquarium.c"),
                *cjson_options, "-lm", "-o", str(binary),
            ], check=True)
            subprocess.run([binary], check=True)


if __name__ == "__main__":
    unittest.main()
