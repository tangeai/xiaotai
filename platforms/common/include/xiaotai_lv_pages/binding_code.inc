static void binding_code_fill(void *context, int x, int y, int w, int h)
{
    binding_code_draw_t *state = context;
    lv_area_t pixel = {state->area.x1 + x, state->area.y1 + y,
                       state->area.x1 + x + w - 1, state->area.y1 + y + h - 1};
    lv_draw_rect(state->draw, &state->style, &pixel);
}

static void binding_code_draw(lv_event_t *event)
{
    binding_code_draw_t state = {.draw = lv_event_get_draw_ctx(event)};
    lv_obj_get_coords(lv_event_get_target(event), &state.area);
    lv_draw_rect_dsc_init(&state.style);
    state.style.bg_color = lv_color_hex(0xFFE066);
    state.style.bg_opa = LV_OPA_COVER;
    state.style.border_width = 0;
    state.style.radius = 0;
    xiaotai_verification_code_draw(s_previous_verification_code,
        state.area.x2 - state.area.x1 + 1, state.area.y2 - state.area.y1 + 1,
        binding_code_fill, &state);
}
