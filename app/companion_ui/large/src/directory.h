// SPDX-License-Identifier: MIT
#pragma once
#include "panel_state.h"
#include <string.h>

/* Page-local copies. Only the owner sees a routing ID. A book revision gates
 * both calls so a row cannot combine the new order with the previous name. */
typedef struct {
    int index, wechat, online;
    uint8_t video_dir;
    bool offline;
    uint64_t token;
    char name[96];
} AppUiContact;
typedef struct {
    char name[96];
    int online, speaking, is_self;
} AppUiRoomMember;

static inline int read_contact(const AppUiSnapshot *s, unsigned row, AppUiContact *out)
{
    AppUiContactMeta meta;
    uint64_t generation=s->live.contacts_generation;
    if (row>=APP_UI_CONTACTS_MAX ||
        panel_contact_meta(generation,(uint16_t)row,&meta)) return -1;
    AppUiContact item={.index=meta.index,.wechat=meta.wechat,.token=meta.token};
    if (meta.wechat) {
        xiaotai_ui_wechat_contact_t wx;
        if (xiaotai_ui_wechat_contact(s->live.wechat_contacts_revision,meta.index,&wx)) return -1;
        memcpy(item.name,wx.name,sizeof(wx.name));
        item.online=meta.online;
        item.video_dir=wx.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX];
    } else {
        xiaotai_ui_contact_t device;
        if (xiaotai_ui_contact(generation,meta.index,&device)) return -1;
        memcpy(item.name,device.name,sizeof(device.name));
        item.online=device.online_known && device.online;
        item.offline=device.online_known && !device.online;
        item.video_dir=device.video_dir;
    }
    if (meta.long_alias[0]) memcpy(item.name,meta.long_alias,sizeof(item.name));
    *out=item;
    return 0;
}

static inline int read_member(uint64_t revision, unsigned index, AppUiRoomMember *out)
{
    xiaotai_ui_room_member_t member;
    AppUiMemberMeta meta;
    if (index>=APP_UI_ROOM_MEMBERS_MAX ||
        xiaotai_ui_room_member(revision,(uint16_t)index,&member) ||
        panel_room_member_meta(revision,(uint16_t)index,&meta)) return -1;
    *out=(AppUiRoomMember){.online=meta.online,.speaking=member.speaking,.is_self=meta.is_self};
    if (meta.long_alias[0]) memcpy(out->name,meta.long_alias,sizeof(out->name));
    else memcpy(out->name,member.name,sizeof(member.name));
    return 0;
}
