/* SPDX-License-Identifier: MIT */
#ifndef DEVICE_OBSERVER_H
#define DEVICE_OBSERVER_H
#include <stdint.h>
#include <stddef.h>
#include <cjson/cJSON.h>
#include "device_action_scope.h"

/* Optional read-only observation channel. This is separate from frozen adapter
 * V1. Install once before runtime workers; callbacks copy all borrowed data and
 * must never call back into the SDK or session coordinator. */
typedef enum { DEVICE_OBS_STARTING, DEVICE_OBS_OFFLINE, DEVICE_OBS_TIME_SYNC,
    DEVICE_OBS_CONNECTING, DEVICE_OBS_BINDING, DEVICE_OBS_ONLINE,
    DEVICE_OBS_ERROR } DeviceObservedPhase;
typedef struct {
    int index, wechat, online;
    char id[96], name[96];
} DeviceObservedContact;

#define DEVICE_OBS_ROOM_MEMBERS_MAX 100
typedef enum {
    DEVICE_OBS_ROOM_IDLE, DEVICE_OBS_ROOM_ASSIGNED, DEVICE_OBS_ROOM_CONNECTING,
    DEVICE_OBS_ROOM_CONNECTED, DEVICE_OBS_ROOM_PAUSED, DEVICE_OBS_ROOM_RECOVERING,
    DEVICE_OBS_ROOM_PENDING, DEVICE_OBS_ROOM_ERROR
} DeviceObservedRoomPhase;
typedef enum {
    DEVICE_OBS_ROOM_OP_NONE, DEVICE_OBS_ROOM_OP_CREATE, DEVICE_OBS_ROOM_OP_JOIN,
    DEVICE_OBS_ROOM_OP_LEAVE, DEVICE_OBS_ROOM_OP_SWITCH, DEVICE_OBS_ROOM_OP_REFRESH
} DeviceObservedRoomOperation;
typedef struct {
    char participant_id[96], device_id[65], name[96];
    int online; /* -1 when the wire snapshot does not provide this fact. */
    int speaking, is_self;
} DeviceObservedRoomMember;
typedef struct {
    uint64_t revision, action_generation, connection_generation;
    DeviceObservedRoomPhase phase;
    DeviceObservedRoomOperation operation;
    int assigned, foreground, connected, talking, pending, error_code;
    char room_id[65], room_code[7], status[160], error[160];
    size_t member_count;
    int total_members; /* -1 until a current room member snapshot is available. */
    int members_truncated;
    DeviceObservedRoomMember members[DEVICE_OBS_ROOM_MEMBERS_MAX];
} DeviceObservedRoomSnapshot;
typedef enum { DEVICE_OBS_AI_NONE, DEVICE_OBS_AI_USER,
    DEVICE_OBS_AI_ASSISTANT } DeviceObservedAiSpeaker;
typedef struct {
    uint64_t media_generation, segment;
    uint32_t audio_pts;
    int has_audio_pts, is_final;
} DeviceObservedAiCaption;

/* Borrowed only during the control-thread callback; consumers deep-copy all
 * values before returning. No device secret key is exposed to app services. */
typedef struct {
    const char *recognition_server, *device_id, *mqtt_token, *ca_file;
} DeviceObservedRuntime;
typedef struct {
    void (*phase)(DeviceObservedPhase phase, const char *status, const char *error);
    void (*binding)(const char *code, int64_t expires);
    void (*contacts)(int wechat, const DeviceObservedContact *items, size_t count);
    void (*ai_text)(const char *text);
    void (*room)(const char *id, int members, int talking);
    void (*session)(int business, int incoming, int connected, const char *peer);
    void (*ai_transcript)(DeviceObservedAiSpeaker speaker, const char *text);
    void (*ai_transcript_timed)(DeviceObservedAiSpeaker speaker, const char *text,
        uint64_t media_generation, uint32_t audio_pts, int has_audio_pts);
    void (*ai_caption)(DeviceObservedAiSpeaker speaker,const char *text,
        const DeviceObservedAiCaption *caption);
    void (*runtime_authenticated)(const DeviceObservedRuntime *runtime);
    void (*runtime_stopped)(void);
    /* MQTT/high-priority notification: invalidate only; never join here. */
    void (*binding_invalidated)(void);
    void (*recognition_notify)(const char *type,const cJSON *payload);
    void (*notification_overflow)(void);
    void (*action_scope)(const DeviceActionScope *scope);
    void (*ai_vision)(uint64_t media_generation, int enabled, const char *error);
    void (*room_snapshot)(const DeviceObservedRoomSnapshot *snapshot);
} DeviceObserverV1;
int device_observer_install(const DeviceObserverV1 *observer);
void device_observe_phase(DeviceObservedPhase phase, const char *status, const char *error);
void device_observe_binding(const char *code, int64_t expires);
void device_observe_contacts(int wechat, const cJSON *array);
void device_observe_ai_text(const char *text);
void device_observe_room(const char *id, int members, int talking);
void device_observe_room_snapshot(const DeviceObservedRoomSnapshot *snapshot);
void device_observe_session(int business, int incoming, int connected, const char *peer);
void device_observe_action_scope(const DeviceActionScope *scope);
void device_observe_ai_vision(uint64_t media_generation, int enabled, const char *error);
/* Complete bounded current paragraph, assembled from actual caption events.
 * The legacy ai_text callback contains status prompts, not conversation text. */
void device_observe_ai_transcript(DeviceObservedAiSpeaker speaker, const char *text);
/* TTS watermark is the most recent received audio frame's start PTS at SDK
 * command arrival, not a promise of phoneme/lip synchronization. Consumers
 * release it when their actual playback consumed_end reaches that watermark.
 * ASR and lifecycle clears always have has_audio_pts=0. */
void device_observe_ai_transcript_timed(DeviceObservedAiSpeaker speaker, const char *text,
    uint64_t media_generation, uint32_t audio_pts, int has_audio_pts);
/* segment identifies one assembled paragraph within a media generation.
 * Partial updates and its final text keep this ID; the next sentence differs.
 * A zero segment denotes a legacy observation without grouping metadata. */
void device_observe_ai_caption(DeviceObservedAiSpeaker speaker,const char *text,
    const DeviceObservedAiCaption *caption);
void device_observe_runtime_authenticated(const DeviceObservedRuntime *runtime);
void device_observe_runtime_stopped(void);
void device_observe_binding_invalidated(void);
void device_observe_recognition_notify(const char *type,const cJSON *payload);
void device_observe_notification_overflow(void);
#endif
