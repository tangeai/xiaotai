/* Air780Exx V1.4 J1. The dedicated LSPI block is independent of CSPI1 / I2S0. */
#include "common_api.h"
#include "luat_lcd.h"
#include "luat_gpio.h"
#include "luat_rtos.h"
#include <stdint.h>
#include <string.h>
#include "xt_internal.h"

enum { LCD_WIDTH=320, LCD_HEIGHT=480, LCD_BL=17, ROWS=32 };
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
        /* Application pixels can live above the low DMA window. Use one
         * bounded, low-PSRAM transfer stripe. The SPI routine completes the
         * transfer before this single display producer reuses the stripe. */
        static uint16_t wire[LCD_WIDTH*ROWS] __attribute__((aligned(32)));
        const uint16_t *part=rgb;
        if((uintptr_t)rgb>=0x0c400000u){
            memcpy(wire,rgb,w*lines*sizeof(*wire));
            part=wire;
        }
        if (!panel.opts || !panel.opts->lcd_draw) return -205;
        if (((uintptr_t)part & 3u) || (w & 1)) {
            static uint16_t line[LCD_WIDTH] __attribute__((aligned(4)));
            for(int i=0;i<lines;i++){
                memcpy(line,part+i*w,w*sizeof(*rgb));
                if(panel.opts->lcd_draw(&panel,x,y+j+i,x+w-1,y+j+i,(luat_color_t*)line)){
                    xt_counts.lcd_errors++;return -203;
                }
            }
        }else if (panel.opts->lcd_draw(&panel,x,y+j,x+w-1,y+j+lines-1,(luat_color_t *)part)) {
            xt_counts.lcd_errors++; return -203;
        }
        rgb+=w*lines;
    }
    xt_counts.display_count++;
    return 0;
}
