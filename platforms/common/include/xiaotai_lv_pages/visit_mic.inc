static void xt_visit_mic(lv_event_t *event, bool on)
{
    lv_area_t area;lv_obj_get_coords(lv_event_get_target(event),&area);
    lv_draw_ctx_t *draw=lv_event_get_draw_ctx(event);
    int x=(area.x1+area.x2)/2,y=(area.y1+area.y2)/2;
    uint32_t color=on?0x72e5b4:0xc0d4e1;
    lv_draw_rect_dsc_t body;lv_draw_rect_dsc_init(&body);body.bg_opa=LV_OPA_COVER;
    lv_area_t box={x-4,y-11,x+4,y+3};
    body.radius=LV_RADIUS_CIRCLE;
    body.bg_color=lv_color_hex(color);
    lv_draw_rect(draw,&body,&box);
    lv_draw_line_dsc_t line;lv_draw_line_dsc_init(&line);line.width=2;line.color=lv_color_hex(color);
    lv_point_t base[]={{x,y+3},{x,y+10},{x-5,y+10},{x+5,y+10}};
    lv_draw_line(draw,&line,&base[0],&base[1]);
    lv_draw_line(draw,&line,&base[2],&base[3]);
    if (!on) {
        lv_point_t slash[]={{x-9,y-9},{x+9,y+9}};
        line.color=lv_color_hex(0xff947e);
        lv_draw_line(draw,&line,&slash[0],&slash[1]);
    }
}
