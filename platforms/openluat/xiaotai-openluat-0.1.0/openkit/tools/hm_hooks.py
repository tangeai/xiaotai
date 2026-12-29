"""Narrow Air UI extension points on the staged HM v1.0.3 copy.
Every edit is unique. Reject source drift instead of silently dropping a feature.
Do not import board drivers, access a port or change the reference checkout.
"""
from pathlib import Path


def patch(path: Path, changes):
    text = path.read_text(encoding="utf-8")
    for before, after in changes:
        if text.count(before) != 1:
            raise ValueError(f"Review HM extension in {path.name}: {before[:72]}")
        text = text.replace(before, after, 1)
    path.write_text(text, encoding="utf-8", newline="\n")


def extend(root: Path):
    for unit in ("ai/ai_call_protocol.c", "ai/tirtc_ai.c"):
        patch(root / unit, [('#include "ai_call_protocol.h"',
                             '#include "ai_call_protocol.h"\n#include "json_id.h"')])
    patch(root / "ai/ai_call_protocol.c", [
        ('snprintf(out->rpc_id,sizeof(out->rpc_id),"%lld",(long long)(int64_t)id->valuedouble)',
         'air_json_id(out->rpc_id,sizeof(out->rpc_id),id->valuedouble)'),
    ])
    patch(root / "ai/tirtc_ai.c", [
        ('snprintf(id,sizeof(id),"%.0f",uid->valuedouble)',
         'air_json_id(id,sizeof(id),uid->valuedouble)'),
    ])
    patch(root / "recorder/page.c", [
        ('用时 %s  ·  长按功能键结束并上传', '用时 %s  ·  点击上传结束录音'),
        ('写入较慢  ·  长按功能键结束并上传', '写入较慢  ·  点击上传结束录音'),
    ])
    patch(root / "user_main.c", [
        ('#include "user_main.h"', '#include "user_main.h"\n#include "screen_settings.h"'),
        ('    (void)tirtc_preferences_init();',
         '    (void)tirtc_preferences_init();\n    air_screen_load();'),
        ('''    /* These preferences affect presentation only; media actions remain explicit. */
    if (action->type == TIRTC_ACTION_SET_IDLE_EXPRESSION ||
        action->type == TIRTC_ACTION_SET_SLEEP_MINUTES ||
        action->type == TIRTC_ACTION_SET_ACK_VOICE) return 0;''',
         '''    if (action->type == TIRTC_ACTION_SET_IDLE_EXPRESSION ||
        action->type == TIRTC_ACTION_SET_SLEEP_MINUTES) return air_screen_change(action);
    if (action->type == TIRTC_ACTION_SET_ACK_VOICE) return -1;'''),
        ('        if (ui_ready) tirtc_network_publish();',
         '        if (ui_ready) tirtc_network_publish();\n        air_screen_poll(now);'),
    ])
    patch(root / "ui/tirtc_ui.c", [
        ('#include "ui_internal.h"',
         '#include "ui_internal.h"\n#include "hm_touch.h"\n#include "screen_settings.h"'),
        ('    ui_copy(s->version, sizeof(s->version), "UI 14 / Starter AI");',
         '''    air_screen_restore(s);
    ui_copy(s->version, sizeof(s->version), "Air " XT_VERSION " / TiRTC 2.6.3");'''),
        # HM delays copying pending_call into ui_state during a gesture.
        # Sample the mailbox too, without invoking a service under the lock.
        ('static void call_end_cb(lv_event_t *event)\n{',
         '''static bool air_call_current(bool check_phase)
{
    tirtc_ui_platform_lock();
    bool match=!call_live || (pending_call.session_id==ui_state.call_session_id &&
               pending_call.type==ui_state.call_type && pending_call.wechat==ui_state.call_wechat &&
               (!check_phase || pending_call.state==ui_state.call_state));
    tirtc_ui_platform_unlock();
    return match;
}

static void call_end_cb(lv_event_t *event)
{'''),
        ('        if (!session || session != ui_state.call_session_id) break;',
         '        if (!session || session != ui_state.call_session_id || !air_call_current(false)) break;'),
        ('static void call_action_cb(lv_event_t *e)\n{',
         'static void call_action_cb(lv_event_t *e)\n{\n    if (!air_call_clicked(e) || !air_call_current(true)) return;'),
        ('    lv_obj_set_style_bg_color(accept_button, lv_color_hex(UI_ACCEPT), 0);',
         '''    air_bind_call_key(accept_button);
    air_bind_call_key(reject_button);
    air_bind_call_key(mute_button);
    air_bind_call_key(camera_button);
    lv_obj_set_style_bg_color(accept_button, lv_color_hex(UI_ACCEPT), 0);'''),
        ('    if (remote_session_active()) return;',
         '    if (air_home_remote_tap()) return;'),
        ('    lv_obj_add_event_cb(tap, ai_cb, LV_EVENT_CLICKED, NULL);',
         '    lv_obj_add_event_cb(tap, air_home_pressed, LV_EVENT_PRESSED, NULL);\n'
         '    lv_obj_add_event_cb(tap, ai_cb, LV_EVENT_CLICKED, NULL);'),
        (r'"远程查看中\n点击电话按钮结束"', r'"远程查看中，点中间控制\n点击电话按钮结束"'),
        ('    (void)route("通讯录", 8, 46, 304, 37, TIRTC_PAGE_CONTACTS);',
         '    (void)route("通讯录", 8, 46, 148, 37, TIRTC_PAGE_CONTACTS);\n    air_menu_recorder();'),
        ('    } else if (held == TIRTC_PAGE_HOME && ui_page == TIRTC_PAGE_HOME && page < 0 &&',
         '''    } else if ((held == TIRTC_PAGE_HOME || held == TIRTC_PAGE_MENU) &&
               held == (int)ui_page && page < 0 &&'''),
    ])
    # Keep the two original admission checks intact. Only the same active
    # session may survive navigation from HOME/CLOCK to its control panel.
    patch(root / "remote/tirtc_remote.c", [
        ("        if (!page_allowed(page) && s_phase!=R_IDLE) s_stop=true;",
         """        bool own_panel=page==TIRTC_PAGE_REMOTE && s_phase==R_ACTIVE &&
                        s_owned && s_generation && !s_stop;
        if (!page_allowed(page) && !own_panel && s_phase!=R_IDLE) s_stop=true;"""),
    ])
    patch(root / "ui/ui_pages.c", [
        ('ui_header("远程监控", TIRTC_PAGE_MENU);', 'ui_header("远程监控", TIRTC_PAGE_HOME);'),
        ('"UI 09 / Starter"', '"Air " XT_VERSION'),
        (r'"\n模组版本  %s"', r'"\n模组  %s"'),
    ])

    # The upstream UI intentionally postpones updates while a pointer is
    # down. Check the latest intent at release as well, outside SDK calls.
    patch(root / "ui/tirtc_ui.c", [
        ('#include "hm_touch.h"', '#include "hm_touch.h"\n#include "gesture.h"'),
        ('    if (cb) lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, (void *)value);',
         '''    lv_obj_add_event_cb(button, air_filter_click, LV_EVENT_CLICKED, NULL);
    if (cb) lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, (void *)value);'''),
        ('    lv_obj_add_event_cb(tap, ai_cb, LV_EVENT_CLICKED, NULL);',
         '''    lv_obj_add_event_cb(tap, air_filter_click, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(tap, ai_cb, LV_EVENT_CLICKED, NULL);'''),
        ('    tirtc_ui_platform_lock(); pending_ai = *s;',
         '''    tirtc_ui_platform_lock();
    if (pending_ai.ai_active != s->ai_active) air_action_context_changed();
    pending_ai = *s;'''),
        ('    tirtc_ui_platform_lock(); pending_remote = *s;',
         '''    tirtc_ui_platform_lock();
    if (pending_remote.generation != s->generation || pending_remote.state != s->state ||
        pending_remote.mic_enabled != s->mic_enabled ||
        pending_remote.speaker_enabled != s->speaker_enabled ||
        pending_remote.camera_enabled != s->camera_enabled)
        air_action_context_changed();
    pending_remote = *s;'''),
        ('    tirtc_ui_platform_lock(); pending_call=*s;',
         '''    tirtc_ui_platform_lock();
    if (pending_call.session_id != s->session_id || pending_call.state != s->state ||
        pending_call.type != s->type || pending_call.wechat != s->wechat)
        air_action_context_changed();
    pending_call=*s;'''),
        ('static void home_phone_press_cb(lv_event_t *event)',
         '''/* Resolve by platform and ID rather than by a potentially stale row.
 * A shortcut must still name the first WeChat peer. Changes to unrelated
 * devices and display names should not invalidate an otherwise valid tap. */
static bool air_current_peer(const tirtc_ui_contact_t *peer, bool shortcut)
{
    bool valid = false;
    tirtc_ui_platform_lock();
    if (!contacts_live) valid = true;
    else if (contacts_available && pending_contacts.known &&
             !pending_contacts.stale && !pending_contacts.loading) {
        for (unsigned i = 0; i < pending_contacts.count; ++i) {
            const tirtc_ui_contact_t *p = &pending_contacts.contacts[i];
            if (p->wechat != peer->wechat) continue;
            if (!strcmp(p->id, peer->id)) {
                valid = p->wechat || p->online;
                break;
            }
            if (shortcut) break;
        }
    }
    tirtc_ui_platform_unlock();
    return valid;
}
static void home_phone_press_cb(lv_event_t *event)'''),
        ('        if (!contact->wechat) continue;',
         '''        if (!contact->wechat) continue;
        if (!air_current_peer(contact, true)) {
            ui_notice("联系人已更新，请返回重试");
            return;
        }'''),
        ('    bool video = (uintptr_t)lv_event_get_user_data(e) != 0;',
         '''    if (!air_current_peer(c, false)) { ui_notice("联系人已更新，请返回重试"); return; }
    bool video = (uintptr_t)lv_event_get_user_data(e) != 0;'''),
    ])
    patch(root / "ui/ui_pages.c", [
        ('#include "ui_internal.h"', '#include "ui_internal.h"\n#include "gesture.h"'),
        ('        if (!room_can_talk()) return;',
         '        if (!room_can_talk() || !air_touch_inside(view.ptt)) return;'),
    ])
