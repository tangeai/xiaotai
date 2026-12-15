"""Exercise the shared call-media decision used by P4 and S3 entry points."""

import re
import unittest

from test_s3_product_regressions import ROOT, function, run_c


RUNTIME = ROOT / "platforms/esp-idf/components/starter_runtime/src/starter_runtime.c"
PRODUCT_UI = ROOT / "platforms/esp-idf/components/starter_product/src/starter_product.c"
BK_PROTOCOL = ROOT / "product/src/xiaotai_call_protocol.c"


class DefaultVideoCall(unittest.TestCase):
    def test_video_capability_and_explicit_voice_request(self):
        source = RUNTIME.read_text()
        selector = function(source, "call_video_for_request")
        for p4, expected in ((1, 1), (0, 0)):
            run_c(f'''
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#define CONFIG_IDF_TARGET_ESP32P4 {p4}
static bool camera_available = true;
static bool starter_media_camera_available(void) {{ return camera_available; }}
{selector}
int main(void) {{
    assert(call_video_for_request(NULL, true));
    assert(call_video_for_request("", true));
    assert(call_video_for_request("video", true));
    assert(call_video_for_request(NULL, false) == false);
    assert(call_video_for_request("video", false) == {expected});
    assert(call_video_for_request("voice", true) == false);
    assert(call_video_for_request("audio", true) == false);
    camera_available = false;
    assert(call_video_for_request(NULL, true) == {p4});
    assert(call_video_for_request("video", true) == {p4});
}}
''')

    def test_home_key_ai_and_refreshed_contacts_use_media_policy(self):
        source = RUNTIME.read_text()
        self.assertIn("dial_contact(index, call_video_for_request(NULL, true));", source)
        self.assertIn("handle_wechat_quick_call();", function(source, "dial_first_contact"))
        self.assertIn("dial_contact(contact_index, call_video_for_request(media, wechat));", source)
        self.assertRegex(source, r'bool media_valid\s*=.*"video"')

    def test_rv1106_wechat_shortcut_uses_platform_order_and_runtime_media(self):
        board = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w"
        core = board / "vendor/device-core/src"
        model = (board / "src/services/app_model.c").read_text()
        runtime = (core / "main.c").read_text()
        run_c(r'''
#include <assert.h>
#include <pthread.h>
#include "app_ui_model.h"
#include "xiaotai_contacts.h"
typedef struct { char video[512]; } DeviceRuntime;
static struct {
    AppUiSnapshot state;
    pthread_mutex_t lock;
    int contacts_blocked, wechat_checked;
    uint64_t quick_after;
} model = {.lock = PTHREAD_MUTEX_INITIALIZER};
static uint64_t now = 100;
static uint64_t model_monotonic_ms(void) { return now; }
static int submissions;
static DeviceProductAction queued;
static int app_control_submit(const DeviceProductAction *action) {
    queued = *action; submissions++; return 0;
}
''' + function(runtime, '_default_call_type') + function(model, 'first_wechat_locked') +
            function(model, 'app_model_quick_wechat') + r'''
int main(void) {
    AppUiSnapshot *s = &model.state;
    s->contact_owner_epoch = 3;
    s->bound = s->online = model.wechat_checked = 1;
    assert(app_model_quick_wechat(3) == -ENOENT);
    s->contacts[0] = (AppUiContact){.id = "device"};
    s->contact_count = 1;
    assert(app_model_quick_wechat(3) == -ENOENT);
    s->contacts[1] = (AppUiContact){.id = "z-first", .wechat = 1};
    s->contacts[2] = (AppUiContact){.id = "a-next", .wechat = 1, .online = 1};
    s->contact_count = 3;
    assert(app_model_quick_wechat(2) == -ESTALE);
    s->session = APP_UI_CALL;
    assert(app_model_quick_wechat(3) == -EBUSY);
    s->session = APP_UI_IDLE; assert(!submissions);
    assert(!app_model_quick_wechat(3));
    assert(submissions == 1 && queued.type == DEVICE_ACTION_DIAL_WX_INDEX);
    assert(!strcmp(queued.target, "z-first") && !queued.call_type[0]);
    DeviceRuntime rt = {.video = "rkmpi://camera0"};
    assert(!strcmp(_default_call_type(&rt), "video"));
    rt.video[0] = 0;
    assert(!strcmp(_default_call_type(&rt), "audio"));
    assert(app_model_quick_wechat(3) == -EBUSY && submissions == 1);
    now += 5000;
    /* The display can hold more contacts than a product snapshot. */
    memset(s->contacts, 0, sizeof(s->contacts));
    s->contacts[24] = (AppUiContact){.id = "w-after-24", .wechat = 1};
    s->contact_count = 25;
    assert(!app_model_quick_wechat(3));
    assert(submissions == 2 && !strcmp(queued.target, "w-after-24"));
    now += 5000;
    model.wechat_checked = 0;
    assert(app_model_quick_wechat(3) == -ENODATA);
    assert(submissions == 3 && queued.type == DEVICE_ACTION_RAW_COMMAND);
    assert(!strcmp(queued.raw_command, "wxcontacts"));
    return 0;
}
''', include_dirs=[board / 'include', core, ROOT / 'product/include', '/usr/include/cjson'],
            sources=[ROOT / 'product/src/xiaotai_contacts.c'], libraries=['cjson', 'pthread'])

    def test_rv1106_home_guidance_never_dials_on_an_unsolicited_contacts_update(self):
        ui = ROOT / 'firmware/rk/rv1106/luckfox-pico-ultra-w/src/ui/app_ui.c'
        source = ui.read_text()
        self.assertIn('quick_wechat_cb', function(source, 'home_shortcuts'))
        self.assertIn('home_contacts_cb', function(source, 'render_menu'))
        run_c(r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef void lv_event_t;
enum {HOME, CLOCK, WECHAT_GUIDE, CONTACTS, APP_UI_IDLE, APP_UI_AI, APP_UI_CONTACTS_MAX = 2};
static struct {
    struct { int bound, online, session; uint64_t contact_owner_epoch;
             int contact_count; struct { int wechat; } contacts[2]; } app;
    int page;
    bool contacts_dirty;
    uint64_t shown_contact_epoch;
} u;
static int result, calls;
static int app_model_quick_wechat(uint64_t epoch) {
    assert(epoch == 3); calls++; return result;
}
static void notify(const char *text) { (void)text; }
static void render(int page) { u.page = page; }
''' + function(source, 'quick_wechat_cb') + function(source, 'resume_wechat_guide') + r'''
int main(void) {
    u.app.online = u.app.bound = 1; u.app.session = APP_UI_IDLE;
    u.app.contact_owner_epoch = 3;
    result = -ENOENT; quick_wechat_cb(0);
    assert(u.page == WECHAT_GUIDE && calls == 1);
    resume_wechat_guide(); assert(calls == 1);
    u.app.contact_count = 1; u.contacts_dirty = true; resume_wechat_guide();
    assert(u.page == WECHAT_GUIDE && calls == 1); /* device only */
    u.app.contact_count = 2; u.app.contacts[1].wechat = 1;
    u.contacts_dirty = true; result = 0; resume_wechat_guide();
    assert(u.page == HOME && calls == 1);
    quick_wechat_cb(0); assert(calls == 2); /* explicit new tap */
    result = -ENOENT; quick_wechat_cb(0);
    u.page = CONTACTS; u.contacts_dirty = true; result = 0; resume_wechat_guide();
    assert(u.page == CONTACTS && calls == 3);
    u.page = CLOCK; result = -ENOENT; quick_wechat_cb(0);
    u.app.contact_owner_epoch++; u.contacts_dirty = true; resume_wechat_guide();
    assert(u.page == HOME && calls == 4);
    u.app.contact_owner_epoch = 3;
    result = -ENODATA; quick_wechat_cb(0);
    assert(u.page == HOME && calls == 5);
    return 0;
}
''')

    def test_bk_device_call_encoder_remains_audio(self):
        source = BK_PROTOCOL.read_text()
        self.assertIn('\\"call_type\\":\\"audio\\"', source)

    def test_home_button_shows_qr_only_when_no_wechat_contact(self):
        handler = function(PRODUCT_UI.read_text(), "start_home_wechat_quick_call")
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#define ESP_OK 0
typedef int esp_err_t;
typedef struct {uint8_t wechat_contact_count;} starter_runtime_product_snapshot_t;
enum {PAGE_HOME_FACE, PAGE_WECHAT_QR};
static int s_page = PAGE_HOME_FACE, result, submitted, count;
static starter_runtime_product_snapshot_t starter_runtime_product_snapshot(void) {
    return (starter_runtime_product_snapshot_t){.wechat_contact_count=count};
}
static esp_err_t starter_runtime_wechat_quick_call(void) {submitted++; return result;}
''' + handler + r'''
int main(void) {
    count=1; start_home_wechat_quick_call();
    assert(submitted==1 && s_page==PAGE_HOME_FACE);
    count=0; start_home_wechat_quick_call();
    assert(submitted==2 && s_page==PAGE_WECHAT_QR);
    s_page=PAGE_HOME_FACE; result=-1;
    start_home_wechat_quick_call();
    assert(submitted==3 && s_page==PAGE_HOME_FACE);
}
''')


if __name__ == "__main__":
    unittest.main()
