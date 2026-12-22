#include "xiaotai_room.h"
#include <string.h>
/* BR28 admission image: room transport is not a supported business. */
void xiaotai_room_init(xiaotai_room_t *room, const char *device_id,
                       const xiaotai_room_port_t *port) { (void)room; (void)device_id; (void)port; }
void xiaotai_room_set_device_id(xiaotai_room_t *room, const char *device_id) { (void)room; (void)device_id; }
void xiaotai_room_tick(xiaotai_room_t *room) { (void)room; }
void xiaotai_room_handle_response(xiaotai_room_t *room,
                                  xiaotai_room_response_t type,
                                  uint32_t request_id, const char *text) { (void)room; (void)type; (void)request_id; (void)text; }
void xiaotai_room_handle_connected(xiaotai_room_t *room,
                                   uint32_t generation) { (void)room; (void)generation; }
void xiaotai_room_handle_command(xiaotai_room_t *room, uint32_t generation,
                                 const char *text) { (void)room; (void)generation; (void)text; }
void xiaotai_room_handle_disconnected(xiaotai_room_t *room,
                                      uint32_t generation, int error) { (void)room; (void)generation; (void)error; }
int xiaotai_room_action(xiaotai_room_t *room, xiaotai_room_action_t action,
                        const char *json) { (void)room; (void)action; (void)json; return -1; }
void xiaotai_room_disconnect(xiaotai_room_t *room, const char *presence) { (void)room; (void)presence; }
void xiaotai_room_assignment_changed(xiaotai_room_t *room) { (void)room; }
void xiaotai_room_closed(xiaotai_room_t *room) { (void)room; }
void xiaotai_room_handle_closed(xiaotai_room_t *room, const char *room_id,
                                int64_t assignment_version) { (void)room; (void)room_id; (void)assignment_version; }
bool xiaotai_room_active(const xiaotai_room_t *room) { (void)room; return false; }
bool xiaotai_room_joined(const xiaotai_room_t *room) { (void)room; return false; }
void xiaotai_room_snapshot(const xiaotai_room_t *room,
                           xiaotai_room_snapshot_t *out) { (void)room; (void)out; if(out) memset(out,0,sizeof(*out)); }
