/* SPDX-License-Identifier: MIT */
#include "device_observer.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
static DeviceObserverV1 sink;
static int installed;
void device_observe_action_scope(const DeviceActionScope *scope) {
    if(sink.action_scope) sink.action_scope(scope);
}
void device_observe_ai_vision(uint64_t media_generation, int enabled, const char *error) {
    if(sink.ai_vision) sink.ai_vision(media_generation, enabled, error ? error : "");
}
int device_observer_install(const DeviceObserverV1 *observer) {
    if (!observer) return -EINVAL;
    if (installed) return -EALREADY;
    sink = *observer; installed = 1; return 0;
}
void device_observe_phase(DeviceObservedPhase phase, const char *status, const char *error) {
    if (sink.phase) sink.phase(phase, status ? status : "", error ? error : "");
}
void device_observe_binding(const char *code, int64_t expires) {
    if (sink.binding) sink.binding(code ? code : "", expires);
}
static const char *field(const cJSON *obj, const char *name) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, name);
    return cJSON_IsString(item) ? item->valuestring : "";
}
static void copy(char *dst, size_t capacity, const char *src) {
    size_t n = strlen(src);
    if (n >= capacity) { n = capacity - 1; while (n && ((unsigned char)src[n] & 0xc0) == 0x80) --n; }
    memcpy(dst, src, n); dst[n] = 0;
}
void device_observe_contacts(int wechat, const cJSON *array) {
    if (!sink.contacts) return;
    DeviceObservedContact items[24]; size_t count = 0; int index = 0;
    const cJSON *item;
    cJSON_ArrayForEach(item, array) {
        if (count == 24) break;
        const char *id = field(item, wechat ? "wx_open_id" : "device_id");
        if (!id[0]) id = field(item, "wx_open_id");
        if (!id[0] || strlen(id) >= sizeof(items[0].id)) { ++index; continue; }
        const char *name = field(item, wechat ? "wx_user_remark" : "remark");
        if (!name[0]) name = field(item, "remark");
        if (!name[0]) name = field(item, "wx_user_nickname");
        if (!name[0]) name = field(item, "nickname");
        if (!name[0]) name = id;
        DeviceObservedContact *out = &items[count++]; memset(out, 0, sizeof(*out));
        out->index = index++; out->wechat = wechat;
        out->online = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "online"));
        copy(out->id, sizeof(out->id), id); copy(out->name, sizeof(out->name), name);
    }
    sink.contacts(wechat, items, count);
}
void device_observe_ai_text(const char *text) { if (sink.ai_text) sink.ai_text(text ? text : ""); }
void device_observe_ai_transcript(DeviceObservedAiSpeaker speaker, const char *text) {
    device_observe_ai_transcript_timed(speaker,text,0,0,0);
}
void device_observe_ai_transcript_timed(DeviceObservedAiSpeaker speaker, const char *text,
        uint64_t media_generation,uint32_t audio_pts,int has_audio_pts) {
    DeviceObservedAiCaption caption={.media_generation=media_generation,
        .audio_pts=audio_pts,.has_audio_pts=has_audio_pts,.is_final=1};
    device_observe_ai_caption(speaker,text,&caption);
}
void device_observe_ai_caption(DeviceObservedAiSpeaker speaker,const char *text,
        const DeviceObservedAiCaption *caption) {
    if(!caption) return;
    if(sink.ai_caption) sink.ai_caption(speaker,text?text:"",caption);
    else if(sink.ai_transcript_timed)
        sink.ai_transcript_timed(speaker,text?text:"",caption->media_generation,caption->audio_pts,caption->has_audio_pts);
    else if(sink.ai_transcript) sink.ai_transcript(speaker,text?text:"");
}
void device_observe_room(const char *id, int members, int talking) {
    if (sink.room) sink.room(id ? id : "", members, talking);
}
void device_observe_room_snapshot(const DeviceObservedRoomSnapshot *snapshot) {
    if(snapshot && sink.room_snapshot) sink.room_snapshot(snapshot);
}
void device_observe_session(int business, int incoming, int connected, const char *peer) {
    if (sink.session) sink.session(business, incoming, connected, peer ? peer : "");
}
void device_observe_runtime_authenticated(const DeviceObservedRuntime *runtime) {
    if(runtime && sink.runtime_authenticated) sink.runtime_authenticated(runtime);
}
void device_observe_runtime_stopped(void) {
    if(sink.runtime_stopped) sink.runtime_stopped();
}
void device_observe_binding_invalidated(void) {
    if(sink.binding_invalidated) sink.binding_invalidated();
}
void device_observe_recognition_notify(const char *type,const cJSON *payload) {
    if(type && sink.recognition_notify) sink.recognition_notify(type,payload);
}
void device_observe_notification_overflow(void) {
    if(sink.notification_overflow) sink.notification_overflow();
}
