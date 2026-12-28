// SPDX-License-Identifier: MIT
#pragma once
#include "panel_state.h"
#include "companion_modes.h"
#include <string.h>

/* Page-local copies. Only the owner sees a routing ID. A book revision gates
 * both calls so a row cannot combine the new order with the previous name. */
typedef struct {
    int index, wechat;
    uint8_t video_dir;
    companion_presence_t presence;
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
#if XIAOTAI_FEATURE_WECHAT
        xiaotai_ui_wechat_contact_t wx;
        if (xiaotai_ui_wechat_contact(s->live.wechat_contacts_revision,meta.index,&wx)) return -1;
        memcpy(item.name,wx.name,sizeof(wx.name));
        item.presence=meta.online?COMP_PRESENCE_ONLINE:COMP_PRESENCE_UNKNOWN;
        item.video_dir=wx.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX];
#else
        return -1;
#endif
    } else {
#if COMPANION_DEVICE_CALL
        xiaotai_ui_contact_t device;
        if (xiaotai_ui_contact(generation,meta.index,&device)) return -1;
        memcpy(item.name,device.name,sizeof(device.name));
        item.presence=companion_device_presence(&device);
        item.video_dir=device.video_dir;
#else
        return -1;
#endif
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
