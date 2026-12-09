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
        run_c(FIXTURE + r"""
#define CONFIG_IDF_TARGET_ESP32P4 0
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
static int text_starts;
static int text_start(void){++text_starts;return 0;}
static void text_stop(void){}
static struct {int (*start)(void); void (*stop)(void);}
    text_display={text_start,text_stop}, *s_text_display;
static void *starter_s3_board_text_display(void){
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
    assert(s_started && (voice_worker || s_display_mode==S3_DISPLAY_LIGHT));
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
    const int modes[] = {S3_DISPLAY_HEADLESS, S3_DISPLAY_LIGHT, S3_DISPLAY_OLED_TEXT};
    for (size_t i=0;i<sizeof(modes)/sizeof(modes[0]);++i) {
        requested_mode=modes[i];
        app_main();
        assert(s_ready && s_started && boot_worker==1 && network==1 && ring_worker==1);
        assert(voice_worker==(requested_mode!=S3_DISPLAY_LIGHT));
        assert(text_starts==(requested_mode==S3_DISPLAY_OLED_TEXT));
        assert(!s_jpeg_buffer && !s_media_workers[3].handle);
        media_init_rollback();
        release(s_voice_queue); s_voice_queue=NULL;
        release(s_ai_ack_queue); s_ai_ack_queue=NULL;
        release(s_tirtc_internal_reserve);
        assert(!live);
        s_call_ring_task=NULL;
        s_ready=s_started=false;
        boot_worker=voice_worker=ring_worker=network=0;
    }
}
""", cflags=["-Wno-unused-variable"])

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
#define LV_FONT_DEFAULT 0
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

    def test_core_s3_id_probe_reads_once_and_releases_bus_on_unknown_and_failure(self):
        source = (ROOT / "boards/m5stack/cores3-lite/board_display.c").read_text()
        run_c(r"""
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#define ESP_OK 0
#define ESP_ERR_NOT_SUPPORTED -2
#define ESP_LOGW(...) ((void)0)
#define ESP_RETURN_ON_ERROR(expr, ...) do { int e=(expr); if(e) return e; } while (0)
#define LCD_PIN_DC 35
#define LCD_PIN_CS 3
#define LCD_HOST 2
#define GPIO_MODE_OUTPUT 1
#define portMAX_DELAY 1000
#define SPI_DEVICE_HALFDUPLEX 1
#define SPI_DEVICE_3WIRE 2
#define SPI_DEVICE_NO_DUMMY 4
#define SPI_TRANS_USE_TXDATA 1
#define SPI_TRANS_CS_KEEP_ACTIVE 2
#define SPI_TRANS_VARIABLE_DUMMY 4
#define SPI_TRANS_USE_RXDATA 8
typedef int esp_err_t;
typedef void *spi_device_handle_t;
typedef struct {
    unsigned clock_speed_hz, mode, spics_io_num, queue_size, flags;
} spi_device_interface_config_t;
typedef struct {
    unsigned flags, length, rxlength;
    uint8_t tx_data[4], rx_data[4];
} spi_transaction_t;
typedef struct {spi_transaction_t base; unsigned dummy_bits;} spi_transaction_ext_t;
static bool device, owns;
static int failure, transfers, dc;
static uint8_t id;
static int gpio_set_direction(int pin,int direction){assert(pin==35);return 0;}
static int gpio_set_level(int pin,int level){assert(pin==35);dc=level;return 0;}
static int spi_bus_add_device(int bus,const spi_device_interface_config_t *cfg,void **out){
    assert(!device && bus==2 && cfg->spics_io_num==3 && cfg->clock_speed_hz==1000000);
    assert(cfg->flags==(SPI_DEVICE_HALFDUPLEX|SPI_DEVICE_3WIRE|SPI_DEVICE_NO_DUMMY));
    device=true; *out=(void *)1; return 0;
}
static int spi_device_acquire_bus(void *d,int timeout){assert(device);owns=true;return 0;}
static void spi_device_release_bus(void *d){assert(owns);owns=false;}
static int spi_bus_remove_device(void *d){assert(!owns && device);device=false;return 0;}
static int spi_device_polling_transmit(void *d,spi_transaction_t *transaction) {
    assert(owns && device);
    ++transfers;
    if (transfers==1) {
        assert(!dc && transaction->tx_data[0]==0x04 && transaction->length==8);
        assert(transaction->flags & SPI_TRANS_CS_KEEP_ACTIVE);
    } else {
        assert(transfers==2 && dc && transaction->rxlength==32);
        assert(((spi_transaction_ext_t *)transaction)->dummy_bits==1);
        transaction->rx_data[0]=id;
    }
    return transfers==failure ? -3 : 0;
}
""" + function(source, "probe_ili9342c") + r"""
int main(void) {
    id=0xe3;
    assert(probe_ili9342c()==ESP_OK && transfers==2 && !device && !owns);
    for (unsigned unknown=0; unknown<=0xff; ++unknown) {
        if (unknown==0xe3) continue;
        id=unknown;transfers=0;
        assert(probe_ili9342c()==ESP_ERR_NOT_SUPPORTED && transfers==2 && !device && !owns);
    }
    for (failure=1;failure<=2;++failure) {
        id=0xe3;transfers=0;
        assert(probe_ili9342c()==-3 && transfers==failure && !device && !owns);
    }
}
""")


if __name__ == "__main__":
    unittest.main()
