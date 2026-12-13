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

/* Read the scaled output, not just the original LVGL framebuffer. At integer
 * scale each source pixel must cover a single flat block, including glyph edges. */
static bool panel_scaled_fixture(SDL_Renderer *renderer,ui_state_t *ui)
{
    int factor=(int)ui->scale;
    if (factor<2 || factor!=ui->scale) return true;
    if (!panel_present(renderer,ui)) return false;
    SDL_Surface *frame=SDL_RenderReadPixels(renderer,NULL);
    if (!frame) return false;
    SDL_Surface *rgb=SDL_ConvertSurface(frame,SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(frame);
    if (!rgb) return false;
    bool ok=rgb->w==320*factor && rgb->h==240*factor;
    for (int y=0;ok && y<rgb->h;++y) {
        const Uint8 *row=(const Uint8 *)rgb->pixels+y*rgb->pitch;
        const Uint8 *first=row-(y%factor)*rgb->pitch;
        for (int x=0;x<rgb->w;++x) {
            if (memcmp(row+x*4,first+(x-x%factor)*4,3)) { ok=false; break; }
        }
    }
    const char *dir=SDL_getenv("XIAOTAI_PANEL_FIXTURES");
    if (dir && *dir) {
        char path[4096];
        SDL_snprintf(path,sizeof(path),"%s/menu-scaled.png",dir);
        ok=SDL_SavePNG(rgb,path) && ok;
    }
    SDL_DestroySurface(rgb);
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
#define DRAW(pg) do { ui.page = pg; CHECK(draw_app(&ui, renderer, texture, gfx, text, aquarium, &devices, &store, &net)); CHECK(lv_obj_get_child_cnt(lv_scr_act())>0); CHECK(panel_fixture(#pg)); } while (0)
#define ACT(a) handle_action(&ui, a, NULL, &devices, &store, NULL, &net)
    CHECK(aquarium_tick(aquarium, 0, &devices));
    CHECK(aquarium->sprites.valid);
    static uint16_t reference[LUA_APP_WIDTH*LUA_APP_HEIGHT];
    scene2d_fb_t fb;
    scene2d_fb_init(&fb,reference,NULL,LUA_APP_WIDTH,LUA_APP_HEIGHT,false);
    scene2d_fb_render_pack_full(&fb,&aquarium->sprites,&aquarium->checkpoint,0);
    CHECK(!memcmp(reference,aquarium->pixels,sizeof(reference)));
    net.owner=XIAOTAI_OWNER_AI;
    net.ai_phase=XIAOTAI_AI_UI_SPEAKING;
    net.ai_columns=0x1234321;
    SDL_strlcpy(net.ai_view.caption,"七加九等于十六。",sizeof(net.ai_view.caption));
    DRAW(PAGE_AQUARIUM);
    CHECK(s_aqua_caption.count==1 && hit_test(&ui,270,18)==ACT_NONE);
    CHECK(hit_test(&ui,85,15)==ACT_AQUARIUM_AI);
    CHECK(hit_test(&ui,55,0)==ACT_AQUARIUM_BACK);
    CHECK(hit_test(&ui,56,0)==ACT_AQUARIUM_AI);
    CHECK(hit_test(&ui,135,38)==ACT_AQUARIUM_AI);
    CHECK(hit_test(&ui,135,39)==ACT_NONE);
    CHECK(pointer_action(&ui,true,90,35)==ACT_NONE);
    CHECK(pointer_action(&ui,false,90,39)==ACT_NONE);
    DRAW(PAGE_AQUARIUM);
    CHECK(s_aqua_caption.count==1);
    CHECK(!strcmp(lv_label_get_text(s_aqua_caption_rows[s_aqua_caption.first]),net.ai_view.caption));
    DRAW(PAGE_HOME_FACE);
    CHECK(!s_aqua_caption.count);
    CHECK(!strcmp(lv_label_get_text(s_state),"AI 回复中"));
    CHECK(!lv_obj_has_flag(s_subtitle,LV_OBJ_FLAG_HIDDEN));
    CHECK(!strcmp(lv_label_get_text(s_subtitle),net.ai_view.caption));
    CHECK(hit_test(&ui,160,100)==ACT_HOME_TAP_FACE);
    CHECK(panel_fixture("home-speaking"));
    ui.ai_history.count=2;
    SDL_strlcpy(ui.ai_history.entries[0].text,"七加九等于多少？",256);
    SDL_strlcpy(ui.ai_history.entries[1].text,net.ai_view.caption,256);
    DRAW(PAGE_AI_CHAT);
    CHECK(lv_obj_get_height(s_ai_history_panel)==188);
    CHECK(strstr(lv_label_get_text(s_ai_history_label),net.ai_view.caption));
    CHECK(hit_test(&ui,20,16)==ACT_AI_BACK && hit_test(&ui,88,210)==ACT_NONE);
    CHECK(panel_fixture("chat-speaking"));
    net.owner=XIAOTAI_OWNER_NONE;
    net.ai_view.caption[0]=0;
    ui.ai_history.count=0;
    DRAW(PAGE_HOME_FACE);
    CHECK(panel_display && lv_obj_get_child_cnt(lv_scr_act()) > 0);
    DRAW(PAGE_HOME_CLOCK);
    CHECK(lv_obj_is_valid(panel_time) && strlen(lv_label_get_text(panel_time))==5);
    CHECK(panel_fixture("clock"));
    DRAW(PAGE_MENU);
    SDL_ScaleMode mode;
    CHECK(SDL_GetTextureScaleMode(panel_texture,&mode) && mode==SDL_SCALEMODE_NEAREST);
    CHECK(panel_scaled_fixture(renderer,&ui));
    CHECK(hit_test(&ui, 240, 115) == ACT_MENU_AQUARIUM);
    CHECK(hit_test(&ui, 100, 210) == ACT_DEBUG);
    CHECK(panel_fixture("menu"));
    CHECK(!strcmp(lv_label_get_text(lv_obj_get_child(shared_panel.buttons[XT_PLAY],0)), "玩一玩"));
    CHECK(!strcmp(lv_label_get_text(lv_obj_get_child(shared_panel.buttons[XT_DEBUG],0)), "调试信息"));
    net.room.assigned = net.room.joined = true;
    net.room.participant_count = net.room.members = 7;
    SDL_strlcpy(net.room.room_code,"123456",sizeof(net.room.room_code));
    net.room.password_set=true;
    net.room.participants[3].self=true;
    net.room.participants[4].speaking=true;
    for (unsigned k=0;k<7;++k)
        SDL_snprintf(net.room.participants[k].id,sizeof(net.room.participants[k].id),"test-device-%u",k+1);
    ui.member_page = 1;
    DRAW(PAGE_ROOM);
    CHECK(panel_fixture("room-members"));
    CHECK(hit_test(&ui, 44, 178) == ACT_ROOM_PREV);
    ACT(ACT_ROOM_PREV);
    CHECK(!ui.member_page);
    DRAW(PAGE_ROOM);
    CHECK(hit_test(&ui, 44, 178) == ACT_NONE);
    ui.member_page = 2;
    DRAW(PAGE_ROOM);
    CHECK(hit_test(&ui, 260, 178) == ACT_NONE);
    net.room.joined=false;
    net.room.connecting=true;
    DRAW(PAGE_ROOM);
    CHECK(hit_test(&ui,220,215)==ACT_NONE);
    CHECK(panel_fixture("room-connecting"));
    net.room.connecting=false;
    net.room.assigned = net.room.joined = false;
    ui.room_step = ROOM_PASSWORD;
    SDL_strlcpy(ui.room_input, "12", sizeof(ui.room_input));
    DRAW(PAGE_ROOM);
    CHECK(hit_test(&ui, 256, 210) == ACT_NONE);
    CHECK(hit_test(&ui, 16, 61) == ACT_ROOM_DIGIT+1);
    CHECK(hit_test(&ui, 302, 61) == ACT_ROOM_DIGIT+3);
    CHECK(hit_test(&ui, 160, 210) == ACT_ROOM_DIGIT);
    CHECK(panel_fixture("room-input"));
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
#if XIAOTAI_DESKTOP_VIDEO
    net.owner=XIAOTAI_OWNER_STREAM;
    net.watch_count=2;
    DRAW(PAGE_MENU);
    CHECK(hit_test(&ui,150,16)==ACT_WATCH_STOP);
    CHECK(panel_fixture("watch-stop"));
    net.owner=XIAOTAI_OWNER_NONE;
#endif
    console_toggle(&ui.console,NULL);
    CHECK(!ui.console.open && !ui.console.line[0]);
    ui.console.open = false;
    DRAW(PAGE_MENU);
    CHECK(!pointer_action(&ui, true, 240, 115));
    CHECK(pointer_action(&ui, false, 240, 115) == ACT_MENU_AQUARIUM);
    ACT(ACT_MENU_AQUARIUM);
    CHECK(ui.page == PAGE_AQUARIUM);
    DRAW(PAGE_AQUARIUM);
    CHECK(hit_test(&ui,160,14)==ACT_AQUARIUM_EXPAND);
    CHECK(hit_test(&ui,270,18)==ACT_NONE);
    ACT(hit_test(&ui,160,14));
    DRAW(PAGE_AQUARIUM);
    CHECK(hit_test(&ui,199,38)==ACT_AQUARIUM_CONTACTS);
    CHECK(hit_test(&ui,199,40)!=ACT_AQUARIUM_CONTACTS);
    CHECK(hit_test(&ui,20,38)==ACT_AQUARIUM_BACK);
    CHECK(panel_fixture("aquarium-expanded"));
    ui.aquarium_menu_until=SDL_GetTicks();
    DRAW(PAGE_AQUARIUM);
    CHECK(hit_test(&ui,160,14)==ACT_AQUARIUM_EXPAND);
    ACT(hit_test(&ui,160,14));
    DRAW(PAGE_AQUARIUM);
    ACT(hit_test(&ui, 270, 18));
    CHECK(ui.page == PAGE_CONTACTS);
    DRAW(PAGE_CONTACTS);
    ACT(hit_test(&ui, 20, 18));
    CHECK(ui.page == PAGE_AQUARIUM);
    DRAW(PAGE_AQUARIUM);
    CHECK(hit_test(&ui,160,14)==ACT_AQUARIUM_EXPAND);
    CHECK(hit_test(&ui,270,18)==ACT_NONE);
    ACT(hit_test(&ui,160,14));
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
#if XIAOTAI_DESKTOP_VIDEO
    CHECK(panel_fixture("dial"));
    CHECK(hit_test(&ui, 232, 148) == ACT_CONTACT_CALL_VIDEO);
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
    net.call = XIAOTAI_STATE_CALL_CONNECTING;
    DRAW(PAGE_CALL);
    CHECK(hit_test(&ui, 160, 189) == ACT_CALL_HANGUP);
    CHECK(hit_test(&ui, 90, 190) == ACT_NONE);
    net.call = XIAOTAI_STATE_CALL_INCOMING;
    net.offer_generation = 2;
    DRAW(PAGE_CALL);
    CHECK(panel_fixture("incoming"));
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
    CHECK(panel_fixture("voice-controls"));
    CHECK(hit_test(&ui, 225, 190) == ACT_CALL_HANGUP);
    ui.return_page = PAGE_AQUARIUM;
    net.visit_role = 2;
    SDL_strlcpy(net.caller,"小钛",sizeof(net.caller));
    DRAW(PAGE_CALL);
    CHECK(panel_fixture("visit"));
    CHECK(hit_test(&ui, 18, 18) == ACT_CALL_HANGUP);
    CHECK(hit_test(&ui, 315, 18) == ACT_AI_MIC_TOGGLE);
    CHECK(hit_test(&ui, 100, 18) == ACT_NONE);
    net.visit_role = 0;
    ui.return_page = PAGE_HOME_FACE;
#if XIAOTAI_DESKTOP_VIDEO
    net.video = true;
    desktop_video_start_mjpeg(3, false);
    DRAW(PAGE_CALL);
    CHECK(panel_fixture("video-controls"));
    CHECK(hit_test(&ui, 165, 175) == ACT_NONE);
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
    CHECK(hit_test(&ui, 150, 185) == ACT_DEBUG);
    store.current = old;
#if XIAOTAI_DESKTOP_THING_CONNECT
    net.error=DESKTOP_BINDING_STORAGE;
    net.binding=XIAOTAI_BINDING_FAILED;
    DRAW(PAGE_HOME_FACE);
    CHECK(hit_test(&ui,150,185)==ACT_RECONNECT_PLATFORM);
    CHECK(panel_fixture("identity-retry"));
    net.error=DESKTOP_BINDING_NO_ERROR;
    net.binding=XIAOTAI_BINDING_ONLINE;
#endif
    DRAW(PAGE_SETTINGS);
    CHECK(hit_test(&ui, 100, 135)==ACT_TOGGLE_SPEAKER);
    CHECK(hit_test(&ui, 230, 135)==ACT_TOGGLE_MIC);
    CHECK(hit_test(&ui, 230, 176)==ACT_TOGGLE_ACK_VOICE);
    CHECK(hit_test(&ui, 144, 208)==ACT_OPEN_NETWORK);
    CHECK(hit_test(&ui, 172, 208)==ACT_RESET_OPEN);
    CHECK(panel_fixture("settings"));
    store.save_status = DESKTOP_PREF_SAVE_FAILED;
    DRAW(PAGE_SETTINGS);
    CHECK(hit_test(&ui, 130, 17) == ACT_PREFS_RETRY);
    CHECK(panel_fixture("settings-save-failed"));
    store.save_status = 0;
    DRAW(PAGE_RESET_CONFIRM);
    DRAW(PAGE_NETWORK);
    CHECK(hit_test(&ui,100,148)==ACT_NONE);
    CHECK(panel_fixture("network-info"));
    ACT(ACT_PLATFORM_SETTINGS);
    DRAW(PAGE_NETWORK);
    CHECK(hit_test(&ui,100,148)==ACT_NONE);
    CHECK(hit_test(&ui,80,213)==ACT_RECONNECT_PLATFORM);
    CHECK(hit_test(&ui,240,213)==ACT_BINDING_OPEN);
    ui_action_t endpoint_action = ACT_NONE;
    char endpoint_change[] = "ep-set https://test.invalid";
    CHECK(strstr(maintenance(&ui,&devices,&store,NULL,&net,endpoint_change,&endpoint_action),"storage failure"));
    CHECK(store.save_status == DESKTOP_PREF_SAVE_FAILED && !strcmp(old.endpoint,store.current.endpoint));
    CHECK(!ui.console.restart);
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
    CHECK(hit_test(&ui,64,208)==ACT_SOUND_WAKE);
    CHECK(panel_fixture("resources"));
    ui.diag_offset=16384;
    DRAW(PAGE_DIAGNOSTICS);
    CHECK(ui.diag_offset>0 && ui.diag_offset<16384);
    CHECK(panel_fixture("resources-bottom"));
    ACT(ACT_DIAG_AUDIO);
    CHECK(ui.diag_offset==0);
    DRAW(PAGE_DIAGNOSTICS);
    CHECK(hit_test(&ui,110,208)==ACT_DIAG_MIC_PERM);
#if defined(__APPLE__)
    CHECK(hit_test(&ui,188,208)==ACT_DIAG_CAM_PERM);
#endif
    CHECK(hit_test(&ui,264,208)==ACT_DIAG_SOUND);
    DRAW(PAGE_EMOJIS);
    DRAW(PAGE_EMOJI_PREVIEW);
    DRAW(PAGE_WECHAT_QR);
    SDL_strlcpy(net.code,"012345",sizeof(net.code));
    net.code_remaining=189;
    net.binding=XIAOTAI_BINDING_WAITING_GRANT;
    DRAW(PAGE_BINDING);
    CHECK(!strcmp(s_previous_verification_code,"012345"));
    DRAW(PAGE_AI_CHAT);
    DRAW(PAGE_AQUARIUM);
    DRAW(PAGE_CALL_RESULT);
#undef ACT
#undef DRAW
#undef CHECK
    return true;
}
