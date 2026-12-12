/* Optional capture of the synthetic test frame only. Never called on real sessions. */
static bool panel_fixture(const char *name)
{
    const char *dir = SDL_getenv("XIAOTAI_PANEL_FIXTURES");
    if (!dir || !*dir) return true;
    SDL_Surface *surface = SDL_CreateSurfaceFrom(320,240,SDL_PIXELFORMAT_RGB565,panel_pixels,640);
    char path[4096];
    SDL_snprintf(path,sizeof(path),"%s/%s.png",dir,name);
    bool ok = surface && SDL_SavePNG(surface,path);
    SDL_DestroySurface(surface);
    return ok;
}

// Render synthetic device states through the real SDL pages without opening a network or camera.
static bool ui_replay(aquarium_t *aquarium, SDL_Renderer *renderer, SDL_Texture *texture,
                      desktop_gfx_t *gfx, desktop_text_t *text)
{
    desktop_devices_t devices = {0};
    desktop_preferences_store_t store = {0};
    desktop_preferences_defaults(&store.current);
    ui_state_t ui = {.scale = 2};
    desktop_network_view_t net = {.binding = XIAOTAI_BINDING_ONLINE, .mqtt_ready = true,
                                  .rtc_ready = true, .audio_available = true, .contacts_loaded = true};
#define CHECK(expr) do { if (!(expr)) { SDL_Log("UI replay failed: %s", #expr); return false; } } while (0)
#define DRAW(pg) do { ui.page = pg; CHECK(draw_app(&ui, renderer, texture, gfx, text, aquarium, &devices, &store, &net)); } while (0)
#define ACT(a) handle_action(&ui, a, NULL, &devices, &store, NULL, &net)
    CHECK(aquarium_tick(aquarium, 0, &devices));
    DRAW(PAGE_HOME_CLOCK);
    CHECK(lv_obj_is_valid(panel_time) && strlen(lv_label_get_text(panel_time))==5);
    CHECK(panel_fixture("clock"));
    DRAW(PAGE_MENU);
    CHECK(hit_test(&ui, 240, 115) == ACT_MENU_AQUARIUM);
    CHECK(hit_test(&ui, 100, 210) == ACT_DEBUG);
    CHECK(panel_fixture("menu"));
    CHECK(!strcmp(lv_label_get_text(lv_obj_get_child(shared_panel.buttons[XT_PLAY],0)), "玩一玩"));
    CHECK(!strcmp(lv_label_get_text(lv_obj_get_child(shared_panel.buttons[XT_DEBUG],0)), "调试信息"));
    net.room.assigned = net.room.joined = true;
    net.room.participant_count = net.room.members = 7;
    ui.member_page = 1;
    DRAW(PAGE_ROOM);
    CHECK(hit_test(&ui, 44, 161) == ACT_ROOM_PREV);
    ACT(ACT_ROOM_PREV);
    CHECK(!ui.member_page);
    DRAW(PAGE_ROOM);
    CHECK(hit_test(&ui, 44, 161) == ACT_NONE);
    ui.member_page = 2;
    DRAW(PAGE_ROOM);
    CHECK(hit_test(&ui, 260, 161) == ACT_NONE);
    net.room.assigned = net.room.joined = false;
    ui.room_step = ROOM_PASSWORD;
    SDL_strlcpy(ui.room_input, "12", sizeof(ui.room_input));
    DRAW(PAGE_ROOM);
    CHECK(hit_test(&ui, 256, 210) == ACT_NONE);
    ui.room_input[0] = 0;
    DRAW(PAGE_ROOM);
    CHECK(hit_test(&ui, 256, 210) == ACT_ROOM_OK);
    DRAW(PAGE_CONTACTS);
    CHECK(hit_test(&ui, 70, 196) == ACT_NONE);
    DRAW(PAGE_MENU);
    CHECK(!pointer_action(&ui,true,100,210));
    ACT(pointer_action(&ui,false,100,210));
    CHECK(ui.console.open);
    DRAW(PAGE_MENU);
    CHECK(hit_test(&ui, 240, 115) == ACT_NONE);
    CHECK(hit_test(&ui, 280, 216) == ACT_DEBUG_SEND);
    CHECK(hit_test(&ui, 36, 185) == ACT_DEBUG_HELP);
    CHECK(hit_test(&ui, 198, 185) == ACT_DEBUG_PAUSE);
    CHECK(hit_test(&ui, 273, 185) == ACT_DEBUG_CLEAR);
    CHECK(lv_obj_is_valid(shared_panel.prompt));
    CHECK(lv_obj_get_width(shared_panel.prompt) > 200);
    desktop_network_t *offline = NULL;
    CHECK(console_append(&ui.console, "status") && console_submit(&ui.console));
    CHECK(pointer_action(&ui,true,280,216) == ACT_NONE);
    CHECK(pointer_action(&ui,false,280,216) == ACT_DEBUG_SEND);
    console_command(&ui, NULL, &devices, &store, &offline, &net);
    CHECK(!*ui.console.line && strstr(ui.console.reply,"mqtt=1"));
    ui.console.app_level = 3;
    console_monitor(&ui.console, &net, 10000);
    CHECK(console_append(&ui.console,"wifi-set test private"));
    DRAW(PAGE_MENU);
    CHECK(!strstr(lv_label_get_text(shared_panel.prompt), "private"));
    CHECK(strstr(lv_label_get_text(shared_panel.reply[0]),"mqtt=1"));
    CHECK(panel_fixture("debug"));
    console_toggle(&ui.console,NULL);
    CHECK(!ui.console.open && !ui.console.line[0]);
    ui.console.open = false;
    DRAW(PAGE_MENU);
    CHECK(!pointer_action(&ui, true, 240, 115));
    CHECK(pointer_action(&ui, false, 240, 115) == ACT_MENU_AQUARIUM);
    ACT(ACT_MENU_AQUARIUM);
    CHECK(ui.page == PAGE_AQUARIUM);
    DRAW(PAGE_AQUARIUM);
    ACT(hit_test(&ui, 270, 18));
    CHECK(ui.page == PAGE_CONTACTS);
    DRAW(PAGE_CONTACTS);
    ACT(hit_test(&ui, 20, 18));
    CHECK(ui.page == PAGE_AQUARIUM);
    DRAW(PAGE_AQUARIUM);
    ACT(hit_test(&ui, 20, 18));
    CHECK(ui.page == PAGE_MENU);
    DRAW(PAGE_CONTACTS);
    CHECK(hit_test(&ui, 150, 140) == ACT_ADD_WECHAT);
    net.contacts.count = 1;
    xiaotai_contact_t *c = &net.contacts.entries[0];
    c->type = XIAOTAI_CONTACT_DEVICE;
    SDL_strlcpy(c->id, "demo", sizeof(c->id));
    SDL_strlcpy(c->name, "测试设备", sizeof(c->name));
    ACT(ACT_ADD_WECHAT);
    CHECK(ui.page == PAGE_WECHAT_QR);
    DRAW(PAGE_CONTACTS);
    ACT(hit_test(&ui, 100, 52));
    CHECK(ui.page == PAGE_CONTACT_DETAIL);
    DRAW(PAGE_CONTACT_DETAIL);
    CHECK(hit_test(&ui, 140, 140) == ACT_NONE);
    c->online = true;
    DRAW(PAGE_CONTACT_DETAIL);
    CHECK(hit_test(&ui, 140, 202) == ACT_NONE);
    devices.info[DESKTOP_CAMERA].count = 1;
    DRAW(PAGE_CONTACT_DETAIL);
    CHECK(hit_test(&ui, 140, 140) == ACT_CONTACT_CALL_VOICE);
#if XIAOTAI_MAC_VIDEO
    CHECK(hit_test(&ui, 140, 202) == ACT_CONTACT_CALL_VIDEO);
#endif
    SDL_strlcpy(c->app_id, "different", sizeof(c->app_id));
    DRAW(PAGE_CONTACT_DETAIL);
    CHECK(hit_test(&ui, 140, 140) == ACT_NONE);
    c->app_id[0] = 0;
    DRAW(PAGE_HOME_FACE);
    CHECK(!pointer_action(&ui, false, 288, 154));
    CHECK(!pointer_action(&ui, true, 110, 120));
    CHECK(pointer_action(&ui, false, 180, 120) == ACT_HOME_TOGGLE_CLOCK);
    CHECK(!pointer_action(&ui, true, 288, 205));
    CHECK(!pointer_action(&ui, false, 288, 154));
    const desktop_preferences_t old = store.current;
    SDL_strlcpy(ui.endpoint_draft, "https://test.invalid", sizeof(ui.endpoint_draft));
    CHECK(!save_endpoint(&ui, &store));
    CHECK(store.save_status == DESKTOP_PREF_SAVE_FAILED && !strcmp(old.endpoint, store.current.endpoint));
    CHECK(strstr(ui.notice, "保存失败"));
    ui.notice[0] = 0;
    net.call = XIAOTAI_STATE_CALL_INCOMING;
    net.offer_generation = 2;
    DRAW(PAGE_CALL);
    CHECK(hit_test(&ui, 90, 190) == ACT_CALL_ACCEPT);
    CHECK(hit_test(&ui, 220, 190) == ACT_CALL_REJECT);
    CHECK(!pointer_action(&ui, true, 90, 190));
    ++net.offer_generation;
    DRAW(PAGE_CALL);
    CHECK(!pointer_action(&ui, false, 90, 190));
    net.offer_generation = 0;
    net.call = XIAOTAI_STATE_CALL_ACTIVE;
    net.call_generation = 3;
    DRAW(PAGE_CALL);
    CHECK(hit_test(&ui, 225, 190) == ACT_CALL_HANGUP);
#if XIAOTAI_MAC_VIDEO
    net.video = true;
    desktop_video_start_mjpeg(3, false);
    DRAW(PAGE_CALL);
    CHECK(hit_test(&ui, 165, 190) == ACT_CAMERA_TOGGLE);
    CHECK(hit_test(&ui, 266, 190) == ACT_CALL_HANGUP);
    for (unsigned step = 1; step <= 5; ++step) {
        CHECK(hit_test(&ui, 280, 56) == ACT_VIDEO_ROTATE);
        ACT(ACT_VIDEO_ROTATE);
        CHECK(ui.video_angle == step * 90 % 360);
    }
    desktop_video_stop();
    net.call_generation++;
    ui.notice[0] = 0;
    net.wechat = true;
    DRAW(PAGE_CALL);
    CHECK(!ui.video_angle && hit_test(&ui, 280, 56) == ACT_NONE);
    CHECK(hit_test(&ui, 165, 190) == ACT_NONE);
    net.video = net.wechat = false;
    ui.notice[0] = 0;
#endif
    net.call = XIAOTAI_STATE_CALL_ENDING;
    DRAW(PAGE_CALL);
    CHECK(hit_test(&ui, 150, 190) == ACT_NONE);
    net.call = XIAOTAI_STATE_WAITING;
    DRAW(PAGE_HOME_CLOCK);
    store.current.endpoint[0] = 0;
    DRAW(PAGE_HOME_FACE);
    CHECK(hit_test(&ui, 150, 185) == ACT_OPEN_NETWORK);
    store.current = old;
    DRAW(PAGE_SETTINGS);
    CHECK(hit_test(&ui, 100, 135)==ACT_TOGGLE_SPEAKER);
    CHECK(hit_test(&ui, 230, 135)==ACT_TOGGLE_MIC);
    CHECK(hit_test(&ui, 230, 176)==ACT_TOGGLE_ACK_VOICE);
    CHECK(panel_fixture("settings"));
    DRAW(PAGE_RESET_CONFIRM);
    DRAW(PAGE_NETWORK);
    ui.cli_platform_mode = true;
    DRAW(PAGE_NETWORK);
    CHECK(hit_test(&ui, 100, 148) == ACT_NONE);
    ui_action_t command = ACT_NONE;
    char ep_set[] = "ep-set https://test.invalid", ep_reset[] = "ep-reset";
    CHECK(strstr(maintenance(&ui, &devices, &store, NULL, &net, ep_set, &command), "--platform"));
    CHECK(strstr(maintenance(&ui, &devices, &store, NULL, &net, ep_reset, &command), "--platform"));
    CHECK(!ui.console.restart && !strcmp(old.endpoint, store.current.endpoint));
    ui.cli_platform_mode = false;
    DRAW(PAGE_DIAGNOSTICS);
    DRAW(PAGE_WECHAT_QR);
    DRAW(PAGE_BINDING);
    DRAW(PAGE_AI_CHAT);
    DRAW(PAGE_AQUARIUM);
    DRAW(PAGE_CALL_RESULT);
#undef ACT
#undef DRAW
#undef CHECK
    return true;
}
