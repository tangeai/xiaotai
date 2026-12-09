#ifndef XIAOTAI_AQUARIUM_H
#define XIAOTAI_AQUARIUM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AQUARIUM_ELEMENTS_MAX 16U
#define AQUARIUM_PACKET_MAX 512U
#define AQUARIUM_GROWTH_CAP 60U
#define AQUARIUM_APPROVAL_MS 30000U
#define AQUARIUM_FOOD_LIFETIME_MS 12000U
#define AQUARIUM_FOOD_FADE_MS 3000U
#define AQUARIUM_FOOD_GROUPS 2U
#define AQUARIUM_FOOD_PARTICLES 3U
#define AQUARIUM_SAVE_MAX 362U
#define AQUARIUM_STATE_TYPE 9U
#define AQUARIUM_STATE_PAYLOAD 31U
#define AQUARIUM_COMMAND 0x18000U /* developer command, not Room 0x2200 */
typedef struct { uint16_t x, y; } aquarium_point_t;
typedef struct {
    uint16_t id, kind, x, y, w, h;
    uint32_t color;
} aquarium_element_t;
typedef struct {
    char id[33];
    uint32_t seed, color;
    aquarium_point_t outline[8];
} aquarium_fish_t;
bool aquarium_fish_is_builtin(const aquarium_fish_t *fish);
/* The existing serialized outline selects the motion profile. */
unsigned aquarium_fish_style(const aquarium_fish_t *fish);
unsigned aquarium_growth_bonus(unsigned eaten, unsigned maximum);
typedef struct {
    uint32_t background;
    uint8_t count;
    aquarium_element_t elements[AQUARIUM_ELEMENTS_MAX];
    aquarium_fish_t fish;
} aquarium_scene_t;
typedef struct {
    uint32_t layout_seed, grass_seconds, checkpoint_epoch;
    uint16_t eaten, light_minute;
    bool automatic_layout;
} aquarium_progress_t;
typedef struct {
    aquarium_point_t origin;
    uint32_t born;
    uint8_t remaining;
} aquarium_food_t;
typedef struct {
    aquarium_point_t point;
    uint8_t opacity;
} aquarium_pellet_t;
typedef enum { AQUARIUM_HOME, AQUARIUM_REQUESTING, AQUARIUM_PENDING,
               AQUARIUM_CONNECTING, AQUARIUM_ACTIVE } aquarium_phase_t;
typedef enum { AQUARIUM_NO_STANDARD_CALL, AQUARIUM_STANDARD_HOST,
               AQUARIUM_STANDARD_GUEST } aquarium_standard_role_t;
typedef enum { AQUARIUM_DIAL, AQUARIUM_ACCEPT, AQUARIUM_REJECT, AQUARIUM_HANGUP } aquarium_call_action_t;
typedef struct {
    /* Adapter reuses the existing device audio-call control plane. Never auto-answer. */
    int (*call)(aquarium_call_action_t action, const char *peer, const char *visit, void *ctx);
    /* Nonblocking, bounded enqueue/copy; >0 means accepted bytes, <0 failure.
     * Serialize all core calls on the product task, never the audio callback. */
    int (*send)(uint32_t command, const void *bytes, size_t length, void *ctx);
    void (*mic)(bool enabled, void *ctx); /* local uplink only, not speaker or RTC teardown */
    void *ctx;
} aquarium_port_t;
typedef struct {
    uint32_t random, behavior_until;
    int32_t x, y, target_x, target_y, speed, desired_speed;
    uint8_t heading, style;
    int8_t turn_rate;
} aquarium_swimmer_t;
typedef struct {
    aquarium_swimmer_t swimmer;
    uint32_t step_ms;
} aquarium_cruise_t;
typedef struct {
    uint32_t count, at_ms, min_gap_ms, max_gap_ms;
} aquarium_snapshot_stats_t;
typedef struct {
    aquarium_scene_t local, display;
    aquarium_fish_t guest;
    aquarium_port_t port;
    aquarium_phase_t phase;
    bool host, mic_enabled, linked, guest_known;
    char peer[65], visit[65];
    uint32_t generation, now, deadline, last_rx, last_tx, motion_seq, rx_motion;
    uint32_t last_feed, feed_count, next_feed, pending_feed, feed_started;
    uint32_t swim_at, swim_feed_at;
    bool swim_feed_active;
    aquarium_swimmer_t swimmers[2];
    uint16_t positions[4];
    aquarium_snapshot_stats_t snapshots;
    aquarium_point_t feed_point, pending_feed_point;
    bool feed_marked, pending_feed_marked;
    uint32_t remote_feed_count;
    unsigned bad_packets;
    aquarium_progress_t progress;
    aquarium_food_t food[AQUARIUM_FOOD_GROUPS];
    uint32_t growth_clock, growth_seq, growth_received, exit_deadline;
    uint16_t guest_eaten, remote_host_eaten;
    uint8_t growth_offers;
    bool growth_enabled, growth_peer, growth_synced, quitting, solo_call, follows_call;
} aquarium_t;
typedef struct {
    aquarium_scene_t scene;
    aquarium_fish_t fish[2];
    uint16_t positions[4];
    uint8_t fish_count;
    bool visiting, mic_enabled, remote_motion;
    aquarium_phase_t phase;
    aquarium_standard_role_t standard_role;
    uint32_t visit_generation, approval_generation, outgoing_generation;
    aquarium_snapshot_stats_t snapshots;
    aquarium_point_t feed_point;
    bool feed_visible;
    char peer_caption[65];
    uint16_t eaten[2];
    uint8_t speaking[2];
    aquarium_pellet_t pellets[AQUARIUM_FOOD_GROUPS * AQUARIUM_FOOD_PARTICLES];
    aquarium_cruise_t cruise;
    /* Fish 0 is the host, fish 1 the visitor. This order is independent of the viewer. */
} aquarium_view_t;

/* Match legacy stock signatures only. Keep saved color, identity and progress. */
bool aquarium_update_default_fish(aquarium_scene_t *scene,const aquarium_progress_t *progress);
void aquarium_upgrade(aquarium_scene_t *scene, aquarium_progress_t *progress,
                      const char *hardware_id, const char *legacy_layout_id);
int aquarium_save_encode(const aquarium_scene_t *scene, const aquarium_progress_t *progress,
                         uint8_t *out, size_t size);
bool aquarium_save_decode(aquarium_scene_t *scene, aquarium_progress_t *progress,
                          const uint8_t *data, size_t size);
void aquarium_progress_restore(aquarium_t *a, const aquarium_progress_t *progress);
void aquarium_clock(aquarium_t *a, uint32_t uptime_ms, uint32_t epoch, uint16_t local_minute);
void aquarium_peer_caption(char *out,size_t size,const char *remark,const char *peer_id);

void aquarium_default_scene(aquarium_scene_t *scene, const char *fish_id, uint32_t seed);
/* Replace only the original stock habitat, keeping the fish and all custom layouts. */
bool aquarium_seed_device_habitat(aquarium_scene_t *scene, const char *device_id);
/* Upgrade the original device-generated fish in place, preserving identity and
 * leaving imported colors and outlines intact. Returns true if it changed. */
bool aquarium_personalize_default_fish(aquarium_fish_t *fish);
bool aquarium_scene_valid(const aquarium_scene_t *scene);
/* Bounded triangulation of eight outline vertices. Zero means draw outline
 * only (degenerate/intersecting data); never pass arbitrary polygons to a GPU. */
unsigned aquarium_fish_triangles(const aquarium_fish_t *fish, uint8_t out[6][3]);
int aquarium_scene_encode(const aquarium_scene_t *scene, uint8_t *out, size_t size);
bool aquarium_scene_decode(aquarium_scene_t *scene, const uint8_t *data, size_t size);
#ifdef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
void aquarium_transport_init(aquarium_t *a, const char *id, const aquarium_port_t *port);
#else
void aquarium_init(aquarium_t *a, const aquarium_scene_t *local, const aquarium_port_t *port);
#endif
bool aquarium_request(aquarium_t *a, const char *peer, const char *visit, bool accepted_contact);
/* The existing call/request assigns room_id asynchronously. Bind its trusted
 * response before admitting RTC; request_id correlates the local dial intent. */
bool aquarium_bind_visit(aquarium_t *a, const char *peer, const char *request_id,
                         const char *server_visit);
bool aquarium_incoming(aquarium_t *a, const char *peer, const char *visit, bool accepted_contact);
bool aquarium_decide(aquarium_t *a, bool accept);
void aquarium_connected(aquarium_t *a, uint32_t generation);
/* Keep the local device in the aquarium with a default visitor fish when an
 * active audio call peer does not speak AQV1 (outside aquarium or older FW). */
bool aquarium_enter_solo_active(aquarium_t *a);
/* Attach the aquarium to an already-active device audio call (mid-call entry)
 * without re-dialing or dropping audio. */
bool aquarium_attach_audio_call(aquarium_t *a, const char *peer, const char *visit,
                                uint32_t generation, bool mic_enabled);
/* Cleanly return the aquarium to HOME without hanging up the underlying call
 * (e.g., when transitioning to a video call). */
void aquarium_detach_keep_call(aquarium_t *a);
bool aquarium_receive(aquarium_t *a, uint32_t generation, const char *authenticated_peer,
                      const uint8_t *data, size_t length);
void aquarium_disconnected(aquarium_t *a, uint32_t generation);
/* Trusted call-control cancellation/rejection, including before RTC connects. */
void aquarium_cancelled(aquarium_t *a, const char *authenticated_peer, const char *visit);
void aquarium_contact_removed(aquarium_t *a, const char *peer, bool authoritative);
void aquarium_contact_event(aquarium_t *a, const char *type, const char *contact_type,
                            const char *action, const char *peer, bool authenticated_platform);
void aquarium_return(aquarium_t *a);
bool aquarium_local_mic(aquarium_t *a, bool enabled);
bool aquarium_feed(aquarium_t *a);
bool aquarium_feed_at(aquarium_t *a, uint16_t x, uint16_t y);
void aquarium_tick(aquarium_t *a, uint32_t now_ms);
/* Advance a private render copy during approval and transport negotiation.
 * This never edits gameplay, the clock of the runtime, or the wire snapshot. */
aquarium_point_t aquarium_cruise_preview(aquarium_cruise_t *cruise, uint32_t now_ms);
void aquarium_view(const aquarium_t *a, aquarium_view_t *view);
#endif
