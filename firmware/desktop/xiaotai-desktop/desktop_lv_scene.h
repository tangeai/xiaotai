#pragma once
#include "xiaotai_lv_widgets.h"

/* A frame is one LVGL tree. SDL supplies image content (camera, icons and
 * expression animation) and the native fallback for glyphs outside the ROM. */
static SDL_Surface *asset_surface;
static SDL_Renderer *asset_renderer;
static lv_img_dsc_t aquarium_image;
static uint8_t layer_data[2][320 * 240 * 3];
static lv_img_dsc_t layers[2];
static unsigned layer_count;

static bool scene_assets_open(void)
{
    asset_surface=SDL_CreateSurface(320,240,SDL_PIXELFORMAT_RGBA32);
    if (asset_surface) asset_renderer=SDL_CreateSoftwareRenderer(asset_surface);
    return asset_renderer!=NULL;
}

static void scene_assets_close(void)
{
    if (asset_renderer) SDL_DestroyRenderer(asset_renderer);
    if (asset_surface) SDL_DestroySurface(asset_surface);
    asset_renderer=NULL;
    asset_surface=NULL;
}

static void scene_clear_assets(void)
{
    SDL_SetRenderDrawColor(asset_renderer,0,0,0,0);
    SDL_RenderClear(asset_renderer);
}

static bool scene_assets(void)
{
    if (!SDL_FlushRenderer(asset_renderer) || layer_count>=SDL_arraysize(layers)) return false;
    uint8_t *out=layer_data[layer_count];
    bool visible=false;
    for (int y=0;y<240;++y) {
        const Uint8 *pixel=(const Uint8 *)asset_surface->pixels+y*asset_surface->pitch;
        for (int x=0;x<320;++x,pixel+=4,out+=3) {
            unsigned a=pixel[3];
            out[2]=(uint8_t)a;
            if (!a) continue;
            visible=true;
            /* SDL source-over to a transparent target is premultiplied. */
            unsigned r=pixel[0],g=pixel[1],b=pixel[2];
            if (a<255) {
                r=SDL_min(255u,r*255/a);
                g=SDL_min(255u,g*255/a);
                b=SDL_min(255u,b*255/a);
            }
            lv_color_t rgb=lv_color_make(r,g,b);
            memcpy(out,&rgb,sizeof(rgb));
        }
    }
    if (!visible) return true;
    lv_img_dsc_t *image=&layers[layer_count];
    *image=(lv_img_dsc_t){.header={.cf=LV_IMG_CF_TRUE_COLOR_ALPHA,.w=320,.h=240},
        .data_size=sizeof(layer_data[0]),.data=layer_data[layer_count++]};
    lv_img_set_src(lv_img_create(lv_scr_act()),image);
    scene_clear_assets();
    return true;
}

static void scene_box(desktop_gfx_t *gfx,float x,float y,float w,float h,float radius,
                      uint32_t fill,uint8_t opacity,uint32_t border,uint8_t alpha,float stroke)
{
    (void)gfx;
    lv_obj_t *box=lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box,x,y);
    lv_obj_set_size(box,w,h);
    lv_obj_set_style_radius(box,radius,0);
    lv_obj_set_style_bg_color(box,lv_color_hex(fill),0);
    lv_obj_set_style_bg_opa(box,opacity,0);
    lv_obj_set_style_border_color(box,lv_color_hex(border),0);
    lv_obj_set_style_border_opa(box,alpha,0);
    lv_obj_set_style_border_width(box,lroundf(stroke),0);
}

static bool scene_font_fits(const char *value,int width,int height,bool wrap)
{
    const char *ptr=value;
    while (*ptr) {
        Uint32 ch=SDL_StepUTF8(&ptr,NULL);
        lv_font_glyph_dsc_t glyph;
        if (ch!='\n' && (!lv_font_get_glyph_dsc(&XIAOTAI_PRODUCT_FONT,&glyph,ch,0) || glyph.is_placeholder))
            return false;
    }
    lv_point_t size;
    lv_txt_get_size(&size,value,&XIAOTAI_PRODUCT_FONT,0,0,wrap ? width : LV_COORD_MAX,LV_TEXT_FLAG_NONE);
    return size.x<=width && size.y<=height;
}

static void scene_text(desktop_text_t *text,const char *value,float x,float y,float w,float h,
                       float size,uint32_t rgb,uint8_t alpha,desktop_text_align_t align,
                       bool center,bool wrap,bool bold)
{
    if (!value || !*value) return;
    if (!scene_font_fits(value,w,h,wrap)) {
        desktop_text_draw(text,value,x,y,w,h,size,rgb,alpha,align,center,wrap,bold);
        return;
    }
    lv_obj_t *label=xt_page_label(lv_scr_act(),value,x,y,w,lv_color_hex(rgb),&XIAOTAI_PRODUCT_FONT);
    lv_obj_set_style_text_opa(label,alpha,0);
    lv_obj_set_style_text_align(label,align==DESKTOP_TEXT_ALIGN_CENTER ? LV_TEXT_ALIGN_CENTER :
                              align==DESKTOP_TEXT_ALIGN_RIGHT ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT,0);
    if (center) {
        lv_point_t bounds;
        lv_txt_get_size(&bounds,value,&XIAOTAI_PRODUCT_FONT,0,0,w,LV_TEXT_FLAG_NONE);
        lv_obj_set_y(label,y+(h-bounds.y)/2);
    }
}
