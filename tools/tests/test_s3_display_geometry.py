"""Run the production LVGL registration against each SPI panel's address space.

ILI9342 is native 320x240; ST7789 is native 240x320. esp_lvgl_port applies
its rotation configuration at registration, overwriting board initialization.
"""
import json
import unittest

from test_s3_product_regressions import ROOT, function, run_c


class S3DisplayGeometryTest(unittest.TestCase):
    def check_registration(self, board, swap, mirror_x, mirror_y):
        source = (ROOT / "platforms/esp-idf/components/starter_product/src/starter_product.c").read_text()
        manifest = json.loads((ROOT / "boards" / board / "board.json").read_text())
        panel = manifest["peripherals"]["display"]
        cfg = manifest["wiring"]["devices"]["display"]
        config = f"""
#define LCD_H_RES {panel['width']}
#define LCD_V_RES {panel['height']}
#define LCD_NATIVE_H_RES 240
#define LCD_NATIVE_V_RES 320
#define LCD_DRAW_LINES {cfg['transfer_pixels'] // panel['width']}
#define LCD_SWAP_XY {int(cfg['swap_xy'])}
#define LCD_MIRROR_X {int(cfg['mirror_x'])}
#define LCD_MIRROR_Y {int(cfg.get('mirror_y', False))}
"""
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define CONFIG_IDF_TARGET_ESP32P4 0
#define ESP_OK 0
#define ESP_ERR_NO_MEM 1
#define ESP_ERR_TIMEOUT 2
#define ESP_RETURN_ON_ERROR(expr, ...) do { int err=(expr); if(err)return err; } while(0)
#define PRODUCT_UI_TASK_PRIORITY 6
#define PRODUCT_UI_TASK_STACK_BYTES 16384
#define PRODUCT_UI_TASK_CORE 0
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define LV_EVENT_ALL 0
#define pdPASS 1
typedef int esp_err_t;
typedef struct { bool swap_xy, mirror_x, mirror_y; } rotation_t;
typedef struct {
    int task_priority, task_stack, task_affinity, task_max_sleep_ms;
    int task_stack_caps, timer_period_ms;
} lvgl_port_cfg_t;
typedef struct {
    void *io_handle, *panel_handle;
    unsigned buffer_size, trans_size, hres, vres;
    bool double_buffer, monochrome;
    rotation_t rotation;
    struct { bool buff_dma, buff_spiram; } flags;
} lvgl_port_display_cfg_t;
typedef struct { void *disp, *handle; } lvgl_port_touch_cfg_t;
static void *s_lvgl_touch;
static void *s_display, *s_lcd_io=(void *)1, *s_lcd_panel=(void *)2;
static void *s_touch=(void *)3;
static unsigned registered, touch_registered, probe_installed;
static bool locked;
static int lvgl_port_init(const lvgl_port_cfg_t *p){return ESP_OK;}
static int lvgl_port_lock(int t){locked=true;return 1;}
static void lvgl_port_unlock(void){locked=false;}
static void product_render_probe_install(void *display){
    assert(locked && display==s_display);probe_installed++;
}
static void on_screen_event(void){}
static void product_tick(void){}
static void call_ring_task(void *arg){}
static void *lv_scr_act(void){return NULL;}
static void lv_obj_add_event_cb(void *o,void (*cb)(void),int e,void *ctx){}
static void render_page(void){}
static void *lv_timer_create(void (*cb)(void),int ms,void *ctx){return (void *)7;}
static int xTaskCreate(void (*fn)(void *),const char *name,int stack,void *ctx,
                       int priority,void **task){*task=(void *)4;return pdPASS;}
''' + config + f'''
static void *lvgl_port_add_disp(const lvgl_port_display_cfg_t *cfg) {{
    /* Match the port's registration update: apply config to panel MADCTL. */
    unsigned address_width = cfg->rotation.swap_xy ? LCD_NATIVE_V_RES : LCD_NATIVE_H_RES;
    unsigned address_height = cfg->rotation.swap_xy ? LCD_NATIVE_H_RES : LCD_NATIVE_V_RES;
    assert(cfg->hres == address_width && cfg->vres == address_height);
    assert(cfg->rotation.swap_xy == {int(swap)});
    assert(cfg->rotation.mirror_x == {int(mirror_x)});
    assert(cfg->rotation.mirror_y == {int(mirror_y)});
    assert(cfg->hres == 320 && cfg->vres == 240);
    /* All four LVGL corners must be writable panel addresses. */
    const unsigned xs[] = {{0,319,319,0}}, ys[] = {{0,0,239,239}};
    for(unsigned i=0;i<4;++i) {{
        assert(xs[i]<address_width && ys[i]<address_height);
    }}
    assert(cfg->buffer_size==320*240 && cfg->trans_size==320*LCD_DRAW_LINES);
    registered++;
    return (void *)5;
}}
static void *lvgl_port_add_touch(const lvgl_port_touch_cfg_t *cfg) {{
    assert(registered==1 && cfg->disp==s_display && cfg->handle==s_touch);
    touch_registered++;
    return (void *)6;
}}
''' + function(source, "lvgl_init") + r'''
int main(void) {
    assert(lvgl_init()==ESP_OK);
    assert(registered==1 && touch_registered==1);
    assert(probe_installed==1);
}
''')

    def test_cores3_camera_at_top_rotation_survives_lvgl_registration(self):
        board = json.loads((ROOT / "boards/m5stack/cores3-lite/board.json").read_text())
        display = board["wiring"]["devices"]["display"]
        self.assertEqual(display["driver"], "ili9342c")
        self.assertFalse(display.get("swap_xy", False))
        self.assertTrue(display["mirror_x"])
        self.assertTrue(display["mirror_y"])
        self.assertEqual(board["wiring"]["devices"]["camera"]["rotation"], 2)

    def test_lckfb_native_portrait_keeps_existing_landscape_transform(self):
        self.check_registration("lckfb/szpi-esp32s3", True, True, False)

    def test_cores3_rotated_touch_corners_match_display_without_overflow(self):
        board = ROOT / "boards/m5stack/cores3-lite"
        manifest = json.loads((board / "board.json").read_text())
        cfg = manifest["wiring"]["devices"]["display"]
        panel = manifest["peripherals"]["display"]
        self.assertTrue(cfg["touch_mirror_x"] and cfg["touch_mirror_y"])
        self.assertFalse(cfg.get("touch_swap_xy", False))
        source = (ROOT / "hal/adapters/spi_lcd.c").read_text()
        run_c(f"#define WIDTH {panel['width']}\n#define HEIGHT {panel['height']}\n" + r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef int xiaotai_err_t;
enum {XIAOTAI_OK, XIAOTAI_ERR_INVALID_ARG, XIAOTAI_ERR_INVALID_STATE, XIAOTAI_ERR_INVALID_RESPONSE};
typedef struct {uint16_t x,y;} xiaotai_touch_point_t;
typedef struct {int native_width,native_height,touch_mirror_x,touch_mirror_y,touch_swap_xy;} xiaotai_display_spi_lcd_config_t;
typedef struct {int open,touch,touch_errors; xiaotai_display_spi_lcd_config_t config;} spi_lcd_t;
static unsigned x,y;
static int touch_read(spi_lcd_t *d,int reg,uint8_t *raw,size_t n){
    assert(reg==2 && n==7);
    memcpy(raw,(uint8_t[]){1,x>>8,x,y>>8,y,0,0},n);
    return 0;
}
''' + function(source, "display_read_touch") + r'''
int main(void){
    spi_lcd_t d={1,1,0,{WIDTH,HEIGHT,1,1,0}};
    const xiaotai_touch_point_t valid[]={{0,0},{319,0},{319,239},{0,239},{160,120}};
    for(size_t i=0;i<sizeof(valid)/sizeof(valid[0]);++i){
        x=valid[i].x; y=valid[i].y;
        xiaotai_touch_point_t p;
        size_t count=0;
        assert(display_read_touch(&d,&p,1,&count)==XIAOTAI_OK && count==1);
        assert(p.x==319-x && p.y==239-y);
        assert(p.x<WIDTH && p.y<HEIGHT);
    }
    assert(d.touch_errors==0);
    x=4095; y=4095;
    xiaotai_touch_point_t p={42,73};
    size_t count=1;
    assert(display_read_touch(&d,&p,1,&count)==XIAOTAI_ERR_INVALID_RESPONSE);
    assert(count==0 && d.touch_errors==1);
    assert(p.x==42 && p.y==73);
}
''')


if __name__ == "__main__":
    unittest.main()
