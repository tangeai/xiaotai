#ifndef TIRTC_ROOM_H
#define TIRTC_ROOM_H
#include "session_arbiter.h"
typedef struct RoomState RoomState;
RoomState *room_create(const char *server, const char *device, const char *bearer,
                       const char *audio, const char *up_format, const char *down_format);
int room_register(RoomState *room);
int room_start(RoomState *room, SessionArbiter *arbiter, SessionCoordinator *coordinator);
void room_shutdown(RoomState *room);
/* Destroy only after tirtc_runtime_stop has drained SDK callbacks. */
void room_destroy(RoomState *room);
void room_sync(RoomState *room,int64_t version);
void room_notify_closed(RoomState *room,const char *room_id,int64_t version);
int room_command(RoomState *room, const char *line);
/* User assignment actions are checked even while the RTC lease is paused.
 * Use action_generation and room_code from the same observed snapshot.
 * Empty room_code denotes no assignment; no SDK or HTTP runs in this call. */
int room_command_checked(RoomState *room, const char *line,
                         uint64_t action_generation,const char *room_code);
/* Headless default is foreground=1. GUI hide/show only changes local intent;
 * the control worker stops/recovers media without leaving cloud membership. */
int room_set_foreground(RoomState *room,int foreground,int page_entered);
void room_ptt(RoomState *room, int pressed);
uint64_t room_action_generation(RoomState *room);
int room_ptt_checked(RoomState *room,uint64_t action_generation,int pressed);
int room_leave_checked(RoomState *room,const SessionLease *lease,uint64_t action_generation);
int room_is_connected(RoomState *room);
/* Negative source fault once per active business generation;0 means none. */
int room_take_media_failure(RoomState *room, uint64_t *generation);
#endif
