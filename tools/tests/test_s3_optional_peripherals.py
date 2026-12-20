"""Exercise the S3 media startup with missing peripherals and mandatory audio."""
import unittest

from test_esp_media_init_failure import FIXTURE
from test_s3_product_regressions import ROOT, function, run_c

MEDIA = ROOT / "platforms/esp-idf/components/starter_media_s3/starter_media.c"


class OptionalPeripherals(unittest.TestCase):
    def test_real_audio_start_error_is_fatal_and_camera_is_not_opened(self):
        source = MEDIA.read_text()
        fixture = FIXTURE.replace(
            "#define szpi_board_camera_adapter() (&s_p4_audio_adapter)",
            """static int audio_error, camera_error, camera_attempts;
static int microphone_and_speaker_start(void *p){return audio_error;}
static int camera_start(void *p){++camera_attempts;return camera_error;}
static __typeof__(s_p4_audio_adapter) camera={0,camera_start,ready,format};
#define szpi_board_camera_adapter() (&camera)
""",
        )
        run_c("#define BOARD_HAS_CAMERA 1\n" + fixture +
              function(source, "media_init_rollback") +
              function(source, "starter_media_init") + r"""
int main(void) {
    s_p4_audio_adapter.start=microphone_and_speaker_start;
    audio_error=-17;
    assert(starter_media_init()==-17);
    assert(!s_ready && !s_initializing && live==0 && camera_attempts==0);
    audio_error=0;
    camera_error=-18;
    assert(starter_media_init()==ESP_OK && s_ready && !s_initializing);
    assert(camera_attempts==0 && s_camera_available);
    assert(!s_jpeg_buffer && s_media_workers[3].handle);
    for (unsigned i=0;i<3;++i) assert(s_media_workers[i].handle);
    media_init_rollback();
    assert(live==0);
}
""", cflags=["-Wno-unused-variable"])

    def test_app_main_reaches_network_and_voice_start_task_with_reduced_product(self):
        app = ROOT / "platforms/esp-idf/main/app_main.c"
        product = ROOT / "platforms/esp-idf/components/starter_product/src/starter_product.c"
        source = MEDIA.read_text()
        for color_lcd in (0, 1):
            with self.subTest(color_lcd=color_lcd):
                run_c(FIXTURE + r"""
#define CONFIG_IDF_TARGET_ESP32P4 0
#define CONFIG_STARTER_LUA_APP 1
#define BOARD_HAS_CAMERA 0
#define STARTER_TASK_STACK_BYTES 8192
#define TIRTC_INTERNAL_RESERVE_BYTES 12000
#define S3_DISPLAY_HEADLESS 0
#define S3_DISPLAY_LIGHT 1
#define S3_DISPLAY_FULL 2
#define S3_DISPLAY_OLED_TEXT 3
#define LCD_H_RES 320
#define LCD_V_RES 240
#define starter_runtime_set_screen_size(...) ((void)0)
#define PRODUCT_VOICE_QUEUE_LENGTH 8
typedef int starter_voice_result_t;
typedef int ai_ack_t;
typedef int esp_app_desc_t;
typedef int esp_chip_info_t;
static bool s_started;
static void *s_voice_queue,*s_ai_ack_queue,*s_call_ring_task,*s_tirtc_internal_reserve;
static int s_display_mode,requested_mode,s_last_interaction_ms,s_hint_due_ms;
static int text_starts, script_starts;
static void init_script_ui(void) { ++script_starts; }
static int text_start(void){++text_starts;return 0;}
static void text_stop(void){}
static struct {int (*start)(void); void (*stop)(void);}
    text_display={text_start,text_stop}, *s_text_display;
static void *xiaotai_board_text_display(void){
    return requested_mode==S3_DISPLAY_OLED_TEXT ? &text_display : NULL;
}
static void starter_start_task(void *p){}
static void call_ring_task(void *p){}
static void headless_product_task(void *p){}
static unsigned boot_worker, voice_worker, ring_worker, network;
static int create_boot_task(void (*task)(void*), void **handle) {
    if (task==starter_start_task) {assert(network);++boot_worker;}
    if (task==headless_product_task) {assert(s_ready && ring_worker);++voice_worker;}
    if (task==call_ring_task) {assert(s_ready);++ring_worker;}
    if (handle) *handle=(void*)1;
    return pdPASS;
}
#undef xTaskCreateWithCaps
#define xTaskCreateWithCaps(fn,n,s,a,p,h,c) ((fn)==headless_product_task ? \
    create_boot_task(fn,h) : create_task(h))
#define xTaskCreate(fn,n,s,a,p,h) create_boot_task(fn,h)
#define ESP_RETURN_ON_FALSE(condition, err, ...) do {if (!(condition)) return err;} while(0)
#define PRODUCT_HINT_FIRST_MS 600
#define heap_caps_register_failed_alloc_callback(...) ((void)0)
#define init_nvs() ESP_OK
#define starter_console_start() ESP_OK
#define setenv(...) 0
#define tzset() ((void)0)
#define esp_app_get_description() NULL
#define esp_app_get_elf_sha256(...) ((void)0)
#define esp_chip_info(...) ((void)0)
#define log_heap_snapshot(...) ((void)0)
#define preferences_load() ((void)0)
#define backlight_set(...) ((void)0)
#define monotonic_ms() 0
static void start_s3_display(void){
    s_display_mode=requested_mode==S3_DISPLAY_OLED_TEXT ? S3_DISPLAY_HEADLESS : requested_mode;
}
static int wifi_manager_start(void){
    assert(s_started && (voice_worker || s_display_mode==S3_DISPLAY_LIGHT ||
                        s_display_mode==S3_DISPLAY_FULL));
    ++network;return ESP_OK;
}
static int audio_error;
static int board_audio_start(void *context){return audio_error;}
""" + function(source, "media_init_rollback")
                    + function(source, "starter_media_init")
                    + function(product.read_text(), "starter_product_start")
                    + function(app.read_text(), "app_main") + r"""
int main(void) {
    s_p4_audio_adapter.start=board_audio_start;
    audio_error=-17;
    app_main();
    assert(!s_ready && !s_started && !boot_worker && !voice_worker && !network && !live);
    audio_error=0;
    const int modes[] = {
        S3_DISPLAY_HEADLESS, S3_DISPLAY_OLED_TEXT,
#if BOARD_HAS_COLOR_LCD
        S3_DISPLAY_LIGHT, S3_DISPLAY_FULL,
#endif
    };
    for (size_t i=0;i<sizeof(modes)/sizeof(modes[0]);++i) {
        requested_mode=modes[i];
        app_main();
        assert(s_ready && s_started && boot_worker==1 && network==1 && ring_worker==1);
        assert(voice_worker==(requested_mode==S3_DISPLAY_HEADLESS ||
                              requested_mode==S3_DISPLAY_OLED_TEXT));
        assert(script_starts==(requested_mode==S3_DISPLAY_FULL));
        assert(text_starts==(requested_mode==S3_DISPLAY_OLED_TEXT));
        assert(!s_jpeg_buffer && !s_media_workers[3].handle);
        media_init_rollback();
        release(s_voice_queue); s_voice_queue=NULL;
        release(s_ai_ack_queue); s_ai_ack_queue=NULL;
        release(s_tirtc_internal_reserve);
        assert(!live);
        s_call_ring_task=NULL;
        s_ready=s_started=false;
        boot_worker=voice_worker=ring_worker=network=text_starts=script_starts=0;
    }
}
""", cflags=["-Wno-unused-variable", f"-DBOARD_HAS_COLOR_LCD={color_lcd}"])

    def test_reduced_view_preserves_binding_and_call_mute_without_nonwake_ack(self):
        product = ROOT / "platforms/esp-idf/components/starter_product/src/starter_product.c"
        run_c(r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef void lv_timer_t;
typedef int starter_voice_result_t;
typedef int starter_runtime_state_t;
enum {STARTER_RUNTIME_WAITING, STARTER_RUNTIME_AI_CONNECTING, STARTER_RUNTIME_AI_ACTIVE,
      STARTER_RUNTIME_CALL_INCOMING, STARTER_RUNTIME_CALL_CONNECTING, STARTER_RUNTIME_CALL_ACTIVE};
enum {S3_DISPLAY_HEADLESS, S3_DISPLAY_OLED_TEXT, S3_DISPLAY_LIGHT};
enum {STARTER_AI_UI_SPEAKING, STARTER_AI_UI_THINKING};
enum {CALL_RING_NONE, CALL_RING_OUTGOING, CALL_RING_INCOMING};
typedef struct {int state, session_generation, last_error;} starter_runtime_status_t;
typedef struct {bool incoming;} starter_service_status_t;
typedef struct {int ai_phase;} starter_runtime_face_snapshot_t;
typedef struct {bool microphone_muted;} starter_media_status_t;
typedef struct {int expires_ms, expected_session; bool male;} ai_ack_t;
static ai_ack_t s_pending_ai_ack;
static struct {unsigned char volume; bool microphone_muted, speaker_muted, acknowledgement_male;}
    s_preferences={7,true,false,false};
static int s_call_ring_kind, s_display_mode=S3_DISPLAY_LIGHT;
static atomic_bool s_binding_saved, s_reduced_feedback_tone;
static bool bound, platform_ready, media_muted, s_binding_saved_displayed;
static int resets, runtime_mutes, text_stops;
static bool text_write_fails;
static void *s_voice_queue, *s_ai_ack_queue;
static void *s_light_labels[4]={(void*)0,(void*)1,(void*)2,(void*)3};
static char labels[4][96];
static int render_text(const char **lines) {
    if (text_write_fails) return -1;
    for (unsigned i=0; i<4; ++i) snprintf(labels[i], sizeof(labels[i]), "%s", lines[i]);
    return 0;
}
static void stop_text(void){++text_stops;}
static const struct {int (*render)(const char **); void (*stop)(void);}
    text_display={render_text,stop_text}, *s_text_display=&text_display;
static starter_runtime_status_t runtime;
#define PRODUCT_VOICE_QUEUE_LENGTH 4
#define pdTRUE 1
#define ESP_OK 0
#define ESP_LOGW(...) ((void)0)
#define XIAOTAI_UI_BIND_URL "Open xiaotai.chat"
#define XIAOTAI_UI_BIND_SUCCESS "Binding saved"
static bool xQueueReceive(void *queue, void *result, int timeout){return false;}
static void xQueueReset(void *queue){++resets;}
static void preferences_poll(void){}
static int monotonic_ms(void){return 5;}
static void handle_voice_result(starter_voice_result_t *result,int now){}
static starter_runtime_status_t starter_runtime_status_snapshot(void){return runtime;}
static int starter_runtime_service_status(starter_service_status_t *service){return 0;}
static starter_runtime_face_snapshot_t starter_runtime_face_snapshot(void){return (starter_runtime_face_snapshot_t){0};}
static starter_media_status_t starter_media_status(void){return (starter_media_status_t){media_muted};}
static bool platform_client_binding_required(void){return !bound;}
static bool platform_client_ready(void){return platform_ready;}
static const char *platform_client_verification_code(void){return "001234";}
static unsigned platform_client_verification_seconds_left(void){return 15;}
static void dispatch_voice_ack(starter_runtime_status_t status, bool call, int now){
    assert(s_pending_ai_ack.expires_ms==0);
}
static void starter_media_set_microphone_muted(bool muted){media_muted=muted;}
static int starter_runtime_call_set_microphone_muted(bool muted){assert(muted);++runtime_mutes;return 0;}
static bool provisioning;
static bool wifi_manager_connected(void){return !provisioning;}
static bool wifi_manager_provisioning(void){return provisioning;}
static const char *wifi_manager_provisioning_ssid(void){return "XiaoTai-1234";}
static const char *wifi_manager_provisioning_url(void){return "http://192.168.4.1";}
static void label_set_text_if_changed(void *label,const char *text){
    (void)snprintf(labels[(uintptr_t)label],sizeof(labels[0]),"%s",text);
}
""" + function(product.read_text(), "starter_product_binding_saved")
    + function(product.read_text(), "binding_saved_pending")
    + function(product.read_text(), "reduced_product_tick") + r"""
int main(void) {
    const int modes[] = {S3_DISPLAY_LIGHT, S3_DISPLAY_OLED_TEXT};
    for (size_t i=0; i<sizeof(modes)/sizeof(modes[0]); ++i) {
        s_display_mode=modes[i];
        bound=false;
        platform_ready=false;
        reduced_product_tick(NULL);
        assert(strstr(labels[0], "xiaotai.chat") && strstr(labels[1], "001234"));
        starter_product_binding_saved();
        bound=true;
        reduced_product_tick(NULL);
        assert(!strcmp(labels[0], "Binding saved"));
        platform_ready=true;
        reduced_product_tick(NULL);
        assert(!strcmp(labels[0], "Wi-Fi online") && !strcmp(labels[1], "Ready"));
        platform_ready=false;
        reduced_product_tick(NULL);
        assert(strcmp(labels[0], "Binding saved"));
    }
    s_display_mode=S3_DISPLAY_OLED_TEXT;
    provisioning=true;
    reduced_product_tick(NULL);
    assert(!strcmp(labels[0], "Wi-Fi setup"));
    assert(!strcmp(labels[1], "AP: XiaoTai-1234"));
    assert(!strcmp(labels[2], "http://192.168.4.1"));
    provisioning=false;
    runtime.state=STARTER_RUNTIME_AI_CONNECTING;
    reduced_product_tick(NULL);
    text_write_fails=true;
    reduced_product_tick(NULL);
    assert(text_stops==1 && s_display_mode==S3_DISPLAY_HEADLESS);
    runtime.state=STARTER_RUNTIME_CALL_CONNECTING;
    reduced_product_tick(NULL);
    reduced_product_tick(NULL);
    assert(media_muted && runtime_mutes==1 && resets==1);
}
""", cflags=["-Wno-unused-function", "-Wno-unused-variable"])

    def test_serial_aquarium_entry_requires_full_ui(self):
        component = ROOT / "platforms/esp-idf/components/starter_product/src"
        source = (component / "starter_aquarium_ui.inc").read_text()
        for dual in ("", "#define CONFIG_STARTER_DUAL_SCRIPT_APP 1\n"):
            run_c(dual + r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
typedef int esp_err_t;
typedef int lv_res_t;
enum {ESP_OK, ESP_ERR_INVALID_STATE, ESP_ERR_TIMEOUT, ESP_ERR_NO_MEM};
enum {LV_RES_OK, SCRIPT_UI_AQUARIUM};
static bool full_ui;
static unsigned requests, locks, unlocks;
static bool starter_product_full_ui_available(void){return full_ui;}
static bool lvgl_port_lock(int timeout){++locks;return true;}
static void lvgl_port_unlock(void){++unlocks;}
static void aqua_open_async(void *unused){}
static int lv_async_call(void (*open)(void *), void *data){++requests;return LV_RES_OK;}
static int script_ui_submit(int command){assert(command==SCRIPT_UI_AQUARIUM);++requests;return ESP_OK;}
""" + function(source, "starter_product_show_aquarium") + r"""
int main(void) {
    assert(starter_product_show_aquarium()==ESP_ERR_INVALID_STATE);
    assert(!requests && !locks && !unlocks);
    full_ui=true;
    assert(starter_product_show_aquarium()==ESP_OK && requests==1);
}
""")

    def test_display_start_selects_full_light_or_headless_from_board_and_allocations(self):
        product = ROOT / "platforms/esp-idf/components/starter_product"
        source = (product / "src/starter_product.c").read_text()
        fake = r"""
#include <assert.h>
#include <stddef.h>
#include "starter_s3_display.h"
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_TIMEOUT -1
#define ESP_ERR_NOT_SUPPORTED -2
#define ESP_LOGW(...) ((void)0)
#define LCD_H_RES width
#define LCD_V_RES height
#define LCD_COLOR_BITS color
#define LCD_DRAW_LINES 10
#define LCD_CANVAS_PIXEL_BUDGET budget
#define BOARD_HAS_COLOR_LCD (!disabled)
static unsigned width, height, color, budget;
static bool disabled, touch, panel_fails, full_fails, light_fails;
static unsigned port, locked, full, light, released, stopped;
static starter_s3_display_mode_t s_display_mode;
static void *s_touch, *s_lcd_io, *s_lcd_panel, *s_board_display;
static int display_hardware_init(void) {
    s_touch = touch ? (void *)1 : NULL;
    return panel_fails ? -1 : 0;
}
static int start_lvgl_port(void) { ++port; return 0; }
static bool lvgl_port_lock(int ms) { assert(!locked++); return true; }
static void lvgl_port_unlock(void) { assert(locked-- == 1); }
static int lvgl_init(void) {
    assert(locked && s_display_mode == S3_DISPLAY_FULL);
    ++full;
    return full_fails ? -1 : 0;
}
static int light_lvgl_init(void) {
    assert(locked && !s_touch && s_display_mode == S3_DISPLAY_LIGHT);
    ++light;
    return light_fails ? -1 : 0;
}
static void unregister_s3_view(void) { assert(locked); ++released; }
static void szpi_board_display_release_touch(void *p) { assert(locked); }
static void szpi_board_display_deinit(void *p) { ++stopped; }
static void lvgl_port_deinit(void) { assert(!locked); }
static void reset(void) {
    width=320; height=240; color=16; budget=320*240;
    touch=true;
    disabled=panel_fails=full_fails=light_fails=false;
    full=light=port=released=stopped=0;
    s_display_mode=S3_DISPLAY_HEADLESS;
}
"""
        run_c(fake + function(source, "start_s3_display") + r"""
int main(void) {
    reset();
    start_s3_display();
    assert(s_display_mode==S3_DISPLAY_FULL && full==1 && !light && !locked);
    reset(); width=128; height=64;
    start_s3_display();
    assert(s_display_mode==S3_DISPLAY_LIGHT && light==1 && !full);
    reset(); touch=false;
    start_s3_display();
    assert(s_display_mode==S3_DISPLAY_LIGHT && light==1 && !full);
    reset(); budget=320*10;
    start_s3_display();
    assert(s_display_mode==S3_DISPLAY_LIGHT && light==1 && !full);
    reset(); full_fails=true;
    start_s3_display();
    assert(s_display_mode==S3_DISPLAY_LIGHT && full==1 && light==1 && released==1);
    reset(); full_fails=light_fails=true;
    start_s3_display();
    assert(s_display_mode==S3_DISPLAY_HEADLESS && released==2 && stopped==1 && !locked);
    reset(); color=1;
    start_s3_display();
    assert(s_display_mode==S3_DISPLAY_HEADLESS && !port && stopped==1);
    reset(); panel_fails=true;
    start_s3_display();
    assert(s_display_mode==S3_DISPLAY_HEADLESS && !port);
    reset(); disabled=true;
    start_s3_display();
    assert(s_display_mode==S3_DISPLAY_HEADLESS && !port && !stopped);
}
""", [product / "include"])

    def test_light_view_allocates_one_stripe_and_only_four_status_labels(self):
        product = ROOT / "platforms/esp-idf/components/starter_product/src/starter_product.c"
        run_c(r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#define LCD_H_RES 128
#define LCD_V_RES 64
#define LCD_DRAW_LINES 10
#define LCD_SWAP_XY 1
#define LCD_MIRROR_X 0
#define LCD_MIRROR_Y 1
#define ESP_OK 0
#define ESP_ERR_NO_MEM -1
#define ESP_ERR_TIMEOUT -2
#define LV_OBJ_FLAG_SCROLLABLE 0
#define XIAOTAI_PRODUCT_FONT (*(int*)0)
#define XIAOTAI_PRODUCT_FONT_SIZE 16
typedef int esp_err_t;
typedef void lv_timer_t;
typedef void lv_obj_t;
typedef struct {
    void *io_handle, *panel_handle;
    unsigned buffer_size, hres, vres;
    struct {bool swap_xy, mirror_x, mirror_y;} rotation;
    struct {bool buff_dma;} flags;
} lvgl_port_display_cfg_t;
static void *s_display, *s_lcd_io=(void*)1, *s_lcd_panel=(void*)2, *s_light_labels[4];
static unsigned labels, timers;
static bool no_stripe, locked;
static void *lvgl_port_add_disp(const lvgl_port_display_cfg_t *cfg) {
    assert(cfg->buffer_size==128*10 && cfg->hres==128 && cfg->vres==64);
    assert(cfg->flags.buff_dma && cfg->rotation.swap_xy && cfg->rotation.mirror_y);
    return no_stripe ? NULL : (void*)3;
}
static bool lvgl_port_lock(unsigned ms) {locked=true; return true;}
static void lvgl_port_unlock(void) {locked=false;}
static void *lv_disp_get_scr_act(void *disp) {assert(locked && disp==s_display); return disp;}
static void *lv_label_create(void *parent) {assert(locked); ++labels; return parent;}
#define lv_obj_set_style_bg_color(...) ((void)0)
#define lv_obj_clear_flag(...) ((void)0)
#define lv_obj_set_style_text_font(...) ((void)0)
#define lv_obj_set_style_text_color(...) ((void)0)
#define lv_obj_set_pos(...) ((void)0)
#define lv_label_set_text_static(...) ((void)0)
static void reduced_product_tick(lv_timer_t *timer) {}
static lv_timer_t *lv_timer_create(void (*tick)(lv_timer_t *), unsigned ms, void *arg) {
    assert(locked && tick==reduced_product_tick && ms==100);
    ++timers;
    return (void*)4;
}
""" + function(product.read_text(), "light_lvgl_init") + r"""
int main(void) {
    no_stripe=true;
    assert(light_lvgl_init()==ESP_ERR_NO_MEM && !locked && !labels && !timers);
    no_stripe=false;
    assert(light_lvgl_init()==ESP_OK && !locked && labels==4 && timers==1);
}
""")

    def test_stock_boards_use_fixed_lcd_drivers(self):
        for board, driver in (("lckfb/esp32s3", "st7789"), ("m5stack/cores3-lite", "ili9341")):
            source = (ROOT / "boards" / board / "board_display.c").read_text()
            start = function(source, "display_start")
            self.assertIn(f"esp_lcd_new_panel_{driver}(", start)
            self.assertIn(".miso_io_num = GPIO_NUM_NC", start)
            self.assertNotIn("spi_device_polling_transmit", source)
            self.assertNotIn("esp_lcd_panel_io_rx_param", source)


if __name__ == "__main__":
    unittest.main()
