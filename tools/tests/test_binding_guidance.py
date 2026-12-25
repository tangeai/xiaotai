"""Replay the binding renderer and preserve its readable verification code."""
import unittest
from test_s3_product_regressions import ROOT, function, run_c


class BindingGuidance(unittest.TestCase):
    def test_esp_binding_steps_and_drawn_digits_are_centered(self):
        source = (ROOT / 'platforms/esp-idf/components/starter_product/src/starter_product.c').read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "''' + str(ROOT / 'product/include/xiaotai_ui_copy.h') + r'''"
#include "''' + str(ROOT / 'product/include/xiaotai_binding_countdown.h') + r'''"
#include "''' + str(ROOT / 'product/include/xiaotai_verification_code.h') + r'''"
typedef struct {int x1,y1,x2,y2;} lv_area_t;
typedef struct {int bg_color,bg_opa,border_width,radius;} lv_draw_rect_dsc_t;
typedef int lv_draw_ctx_t;
typedef int lv_obj_t;
typedef int lv_event_t;
typedef struct {lv_draw_ctx_t *draw;lv_area_t area;lv_draw_rect_dsc_t style;} binding_code_draw_t;
#define LV_OBJ_FLAG_SCROLLABLE 1
#define LV_OBJ_FLAG_CLICKABLE 2
#define LV_TEXT_ALIGN_CENTER 1
#define LV_EVENT_DRAW_MAIN 3
#define LV_OPA_COVER 255
static int object,steps,aligned,draws,countdowns,successes,scale=1;
static char s_previous_verification_code[]="012345";
static bool provisioning=true;
static bool s_binding_saved;
#define atomic_load(p) (*(p))
static lv_obj_t *s_binding_countdown_label;
static unsigned s_binding_displayed_seconds;
static unsigned platform_client_verification_seconds_left(void){return provisioning ? 190 : 0;}
static int lv_color_hex(int c){return c;}
static void render_header(lv_obj_t*s,const char*t){assert(!strcmp(t,"绑定设备"));}
static lv_obj_t*make_label(lv_obj_t*s,const char*t,int x,int y,int w,int c){
 if(!strcmp(t,XIAOTAI_UI_BIND_SUCCESS)){assert(y==112 && x==8 && w==304);successes++;}
 if(!strcmp(t,"有效期剩余 190 秒") || !strcmp(t,"正在刷新验证码…")){assert(y==191 && x==8 && w==304);countdowns++;}
 if(strstr(t,"https://xiaotai.chat") || !strcmp(t,"首次使用先注册，已有账号直接登录") || !strcmp(t,"选择「添加设备」，输入下方验证码")){
  assert(y>=34 && y+16<=120 && x==8 && w==304);steps++;
 }
 return &object;
}
static lv_obj_t*lv_obj_create(lv_obj_t*s){return &object;}
static void lv_obj_set_pos(lv_obj_t*s,int x,int y){assert(x==20 && y==120);}
static void lv_obj_set_size(lv_obj_t*s,int w,int h){assert(w==280 && h==66);}
static void set_bg(lv_obj_t*s,int c){}
static void lv_obj_set_style_radius(lv_obj_t*s,int r,int p){}
static void lv_obj_clear_flag(lv_obj_t*s,int f){}
static void lv_obj_set_style_text_align(lv_obj_t*s,int a,int p){assert(a==LV_TEXT_ALIGN_CENTER);aligned++;}
static bool platform_client_provisioning(void){return provisioning;}
static lv_draw_ctx_t *lv_event_get_draw_ctx(lv_event_t*e){return &object;}
static lv_obj_t *lv_event_get_target(lv_event_t*e){return &object;}
static void lv_obj_get_coords(lv_obj_t*o,lv_area_t*a){*a=(lv_area_t){80,120,80+280*scale-1,120+66*scale-1};}
static void lv_draw_rect_dsc_init(lv_draw_rect_dsc_t*d){memset(d,0,sizeof(*d));}
static void lv_draw_rect(lv_draw_ctx_t*d,lv_draw_rect_dsc_t*s,lv_area_t*a){
 assert(s->bg_color==0xFFE066 && s->bg_opa==255);
 assert(a->x1>=80 && a->x2<80+280*scale && a->y1>=120 && a->y2<120+66*scale);draws++;
}
static void lv_obj_add_event_cb(lv_obj_t*o,void(*cb)(lv_event_t*),int event,void*u){assert(event==LV_EVENT_DRAW_MAIN);cb(&object);}
''' + function(source, 'binding_code_fill') + function(source, 'binding_code_draw') + function(source, 'render_binding') + r'''
int main(void){render_binding(&object);scale=2;provisioning=false;render_binding(&object);assert(steps==6 && aligned==10 && countdowns==2 && draws>100);s_binding_saved=true;render_binding(&object);assert(successes==1 && aligned==11 && countdowns==2 && steps==6); }
''')

    def test_geometric_digits_keep_leading_zero_and_fit_both_layouts(self):
        run_c(r'''
#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include "''' + str(ROOT / 'product/include/xiaotai_verification_code.h') + r'''"
static int w,h,minx,miny,maxx,maxy,count;
static void fill(void*c,int x,int y,int width,int height){
 assert(x>=0 && y>=0 && x+width<=w && y+height<=h);
 if(x<minx)minx=x;
 if(y<miny)miny=y;
 if(x+width>maxx)maxx=x+width;
 if(y+height>maxy)maxy=y+height;
 count++;
}
static int render(const char *code,int width,int height){
 w=width;h=height;minx=miny=INT_MAX;maxx=maxy=count=0;
 xiaotai_verification_code_draw(code,w,h,fill,0);
 assert(count>0 && abs(miny-(h-maxy))<=1);
 if(code==0 || code[0]!='1')assert(abs(minx-(w-maxx))<=1);
 return count;
}
int main(void){
 int compact=render("012345",280,66);assert(maxy-miny>=49);
 assert(render("012345",560,132)==compact);assert(maxy-miny>=98);
 assert(render("112345",280,66)!=compact);
 render("",280,66);render(0,280,66);render("12345x",280,66);
 count=0;xiaotai_verification_code_draw("012345",20,5,fill,0);assert(count==0);
}
''')

if __name__ == '__main__':
    unittest.main()
