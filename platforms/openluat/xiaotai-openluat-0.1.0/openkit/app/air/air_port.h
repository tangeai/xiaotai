#ifndef AIR_PORT_H
#define AIR_PORT_H
#include "xt_services.h"
#include "ui/tirtc_ui.h"
extern const xt_services_t *xt;
int air_ui_open(void);
void air_ui_step(void);
unsigned air_input_count(void);
void air_ui_stats(void);
void air_storage_poll(void);
void air_feature_status(bool force);
void air_status(bool force);
/* Count real frames and blocks throughout, limit only verbose USB output. */
extern volatile unsigned air_reporting_video;
void air_call_watch(void);
void air_call_screen_reset(void);
unsigned air_call_screen_count(void);
void air_call_screen_update(uint32_t at);
void air_call_mic(uint32_t *,uint32_t *,uint32_t *);
void air_call_tx_quality(uint32_t *,uint32_t *,uint32_t *,uint32_t *);
void air_face_interrupt(void);
bool air_call_controls_visible(void);
void air_frame_shown(void);
void air_video_fit(uint16_t *,const uint16_t *,unsigned,unsigned,bool);
unsigned air_wx_view_side(void);
void air_square_view(uint16_t *,const uint16_t *,unsigned,unsigned,bool,unsigned);
bool air_video_window(const uint16_t *,unsigned,unsigned);
void air_video_damage(void);
void air_video_replay_idle(void);
void air_video_after_gui(void);
/* Single producer, mailbox handoff, single presenter. Only integer
 * timestamps and end-of-call counters are retained. */
void air_video_stamp(uint32_t received,uint32_t start,uint32_t decoded,uint32_t posted);
void air_video_latch(bool native);
void air_video_consume(void);
void air_video_drawn(uint32_t began,uint32_t end);
typedef struct {
    uint32_t incoming,ms,tx,rx,in,net_gap,net_stalls,net_burst,stale,expired,rx_err;
    uint32_t tx_gap,tx_work,tx_skip,rx_gap,rx_work,dec_work,pack_work;
    uint32_t first_in,first_take,first_dec,first_post,first_w,first_h,rx_bytes;
    uint32_t tx_peak,tx_late,tx_err,tx_send_ms;
} air_video_totals_t;
void air_video_finish(const air_video_totals_t *,uint32_t since);
uint16_t *air_video_back_buffer(void);
void air_call_screen_stats(uint32_t since);
#endif
