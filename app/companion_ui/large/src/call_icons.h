// SPDX-License-Identifier: MIT
#pragma once
#include "lvgl.h"
#include <stdint.h>
#include <stdbool.h>

/* Stateless vector drawing shared by the home shortcut and call controls. */
static void draw_segment(lv_layer_t *ctx, lv_draw_line_dsc_t *line, lv_point_t a, lv_point_t b)
{
    line->p1 = (lv_point_precise_t){a.x, a.y};
    line->p2 = (lv_point_precise_t){b.x, b.y};
    lv_draw_line(ctx, line);
}

static void draw_arc(lv_layer_t *ctx, lv_draw_arc_dsc_t *arc, lv_point_t center,
                     unsigned radius, unsigned start, unsigned end)
{
    arc->center = center;
    arc->radius = radius;
    arc->start_angle = start;
    arc->end_angle = end;
    lv_draw_arc(ctx, arc);
}

static void call_control_draw(lv_event_t *event)
{
    lv_obj_t *obj=lv_event_get_target(event);int kind=(int)(intptr_t)lv_event_get_user_data(event);
    lv_layer_t *ctx=lv_event_get_layer(event);lv_area_t r;lv_obj_get_coords(obj,&r);
    int cx=r.x1+lv_obj_get_width(obj)/2,cy=r.y1+24;
    bool muted=lv_obj_has_state(obj,LV_STATE_CHECKED);uint32_t ink=kind==2 || muted?0xFFC1C7:0xF0FAFF;
    lv_draw_line_dsc_t line;lv_draw_line_dsc_init(&line);line.color=lv_color_hex(ink);line.width=2;line.round_start=line.round_end=1;
    lv_draw_rect_dsc_t rect;lv_draw_rect_dsc_init(&rect);rect.bg_opa=LV_OPA_TRANSP;
    rect.border_color=lv_color_hex(ink);rect.border_width=2;rect.radius=4;
    if(kind==0){
        lv_area_t body={cx-16,cy-10,cx+6,cy+10};lv_draw_rect(ctx,&rect,&body);
        rect.bg_opa=LV_OPA_COVER;rect.bg_color=lv_color_hex(ink);rect.border_width=0;
        lv_draw_triangle_dsc_t lens;lv_draw_triangle_dsc_init(&lens);
        lens.color=rect.bg_color;lens.opa=LV_OPA_COVER;
        lens.p[0]=(lv_point_precise_t){cx+8,cy-5};lens.p[1]=(lv_point_precise_t){cx+18,cy-11};
        lens.p[2]=(lv_point_precise_t){cx+18,cy+11};lv_draw_triangle(ctx,&lens);
    }else if(kind==1){
        rect.radius=6;lv_area_t capsule={cx-6,cy-14,cx+6,cy+4};lv_draw_rect(ctx,&rect,&capsule);
        lv_draw_arc_dsc_t arc;lv_draw_arc_dsc_init(&arc);arc.color=lv_color_hex(ink);arc.width=2;arc.rounded=1;
        lv_point_t center={cx,cy-1};draw_arc(ctx,&arc,center,11,0,180);
        lv_point_t a={cx,cy+11},b={cx,cy+16};draw_segment(ctx,&line,a,b);
        a=(lv_point_t){cx-7,cy+16};b=(lv_point_t){cx+7,cy+16};draw_segment(ctx,&line,a,b);
    }else{
        lv_draw_arc_dsc_t arc;lv_draw_arc_dsc_init(&arc);arc.color=lv_color_hex(ink);arc.width=5;arc.rounded=1;
        lv_point_t center={cx,cy+8};draw_arc(ctx,&arc,center,16,215,325);
        rect.border_width=0;rect.bg_opa=LV_OPA_COVER;rect.bg_color=lv_color_hex(ink);rect.radius=3;
        lv_area_t left={cx-18,cy-2,cx-10,cy+6},right={cx+10,cy-2,cx+18,cy+6};
        lv_draw_rect(ctx,&rect,&left);lv_draw_rect(ctx,&rect,&right);
    }
    if(muted){line.width=3;lv_point_t a={cx-20,cy-18},b={cx+20,cy+18};draw_segment(ctx,&line,a,b);}
}
static void draw_handset(lv_layer_t *ctx, lv_area_t r, lv_draw_line_dsc_t line)
{
    lv_draw_rect_dsc_t disc;lv_draw_rect_dsc_init(&disc);disc.bg_opa=LV_OPA_COVER;
    disc.bg_color=lv_color_hex(0xF4FFF8);disc.radius=LV_RADIUS_CIRCLE;
    lv_area_t circle={r.x1+17,r.y1+17,r.x1+67,r.y1+67};lv_draw_rect(ctx,&disc,&circle);
    /* Telephone handset inside the existing green shortcut. */
    line.color=lv_color_hex(0x168D50);line.width=5;
    static const lv_point_t handset[]={{29,27},{26,33},{29,43},{41,55},{51,58},{57,54},{52,46},{46,48},{36,38},{38,32},{32,26},{29,27}};
    for(unsigned i=1;i<sizeof(handset)/sizeof(handset[0]);i++){
        lv_point_t a={r.x1+handset[i-1].x,r.y1+handset[i-1].y},b={r.x1+handset[i].x,r.y1+handset[i].y};
        draw_segment(ctx,&line,a,b);
    }
}
