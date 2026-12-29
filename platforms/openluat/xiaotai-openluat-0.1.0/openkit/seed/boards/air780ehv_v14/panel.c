/* Air780Exx V1.4 J1. The dedicated LSPI block is independent of CSPI1 / I2S0. */
#include "common_api.h"
#include "luat_lcd.h"
#include "luat_gpio.h"
#include "luat_rtos.h"
#include "xt_internal.h"

enum { LCD_WIDTH=320, LCD_HEIGHT=480, LCD_BL=17, ROWS=16 };
static luat_lcd_conf_t panel={
    .port=LUAT_LCD_HW_ID_0,.opts=&lcd_opts_st7796,.pin_dc=0xff,.pin_rst=36,
    .pin_pwr=0xff,.direction=0,.w=LCD_WIDTH,.h=LCD_HEIGHT,.lcd_cs_pin=0xff,
    .bus_speed=51000000,.auto_flush=1,.interface_mode=LUAT_LCD_IM_4_WIRE_8_BIT_INTERFACE_I
};
typedef char pixel_size_is_16_bits[(sizeof(luat_color_t)==2)?1:-1];
int xt_screen_light(int enabled) {
    if (!panel.is_init_done) return -204;
    int level=enabled?0:1;
    int rc=luat_gpio_set(LCD_BL,level);
    if(rc) return rc;
    luat_rtos_task_sleep(10);
    int value=luat_gpio_get(LCD_BL);
    xt_report("live.lcd.gpio17",value);
    return value==level?0:-205;
}
int xt_screen_init(void) {
    if(panel.is_init_done) return 0;
    int rc=xt_pin(LCD_BL,1);
    if (rc) return rc;
    luat_lcd_service_init(60);
    luat_lcd_IF_init(&panel);
    rc=luat_lcd_init(&panel);
    if (!rc && !panel.is_init_done) return -204;
    if (!rc) {
        /* ST7796S DCS manual brightness. No change to panel bias, LED current
         * or power supplies. Modules with a dedicated BLK input can ignore it. */
        const uint8_t cabc_off=0,manual=0x24,full=0xff;
        xt_report("lcd.cabc.off",lcd_write_cmd_data(&panel,0x55,&cabc_off,1));
        xt_report("lcd.ctrl.manual",lcd_write_cmd_data(&panel,0x53,&manual,1));
        xt_report("lcd.dbv.255",lcd_write_cmd_data(&panel,0x51,&full,1));
        /* Q4 is an inverter. Low at U1.100 releases J1.8 high for full light. */
        rc=xt_pin(LCD_BL,0);
        luat_rtos_task_sleep(10);
        xt_report("lcd.bl.gpio17",luat_gpio_get(LCD_BL));
    }
    return rc;
}
int xt_screen_write(int x,int y,int w,int h,const uint16_t *rgb) {
    if (!rgb || !panel.is_init_done || x<0 || y<0 || w<1 || h<1 ||
        x>LCD_WIDTH-w || y>LCD_HEIGHT-h) return -202;
    for (int j=0;j<h;j+=ROWS) {
        int lines=(h-j<ROWS)?(h-j):ROWS;
        /* EC718HM LSPI takes 16-bit words in native order. The selected HW
         * draw path waits for the transfer. Its legacy API lacks const. */
        if (luat_lcd_draw(&panel,x,y+j,x+w-1,y+j+lines-1,(luat_color_t *)rgb)) {
            xt_counts.lcd_errors++; return -203;
        }
        rgb+=w*lines;
    }
    xt_counts.display_count++;
    return 0;
}
