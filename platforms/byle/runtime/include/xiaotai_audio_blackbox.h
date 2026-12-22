#ifndef XIAOTAI_AUDIO_BLACKBOX_H
#define XIAOTAI_AUDIO_BLACKBOX_H
#include <stdint.h>
#if defined(XIAOTAI_195D1) && defined(XIAOTAI_DIAG193)
void x195d_note(const char *line);
#define X195D(stage) x195d_note("[X195D] " stage "\n")
#else
#define X195D(stage) ((void)0)
#endif
#if __has_include("xiaotai_page_diag_config.h")
#include "xiaotai_page_diag_config.h"
#endif
#ifndef XIAOTAI_AUDIO_BLACKBOX
#define XIAOTAI_AUDIO_BLACKBOX 0
#endif
#ifndef XIAOTAI_XBB_DISABLE_MEMORY_TIMER
#define XIAOTAI_XBB_DISABLE_MEMORY_TIMER 1
#endif
#ifndef XIAOTAI_XBB_SUMMARY_TASK
#define XIAOTAI_XBB_SUMMARY_TASK 1
#endif
#if XIAOTAI_AUDIO_BLACKBOX
#ifdef XIAOTAI_DIAG193
void x193_poll(unsigned now);
#endif
void xbb6_work(unsigned now);
void xbb7_tick(unsigned core,unsigned current);
void xbb6_tx_begin(void);
void xbb6_tx_end(unsigned elapsed,unsigned failed);
void xbb6_gate(unsigned paused);
void xbb_init(void);
void xbb_irq_at(uint32_t now);
void xbb_begin(unsigned codec,uint32_t now);
void xbb_end(uint32_t now,unsigned fault);
void xbb_queue(int depth,unsigned pending_bytes);
void xbb_write_before(uint32_t now);
void xbb_write_after(uint32_t now,unsigned wanted,int accepted);
void xbb_sleep_before(uint32_t now,int depth,unsigned pending_bytes);
void xbb_sleep_after(uint32_t now,int depth,unsigned pending_bytes);
void xbb_decode(uint32_t elapsed);
void xbb_frame_end(void);
/* v4: ordinary task/callback observations; never called from the DAC IRQ. */
unsigned xbb_rx_enter(unsigned codec,uint32_t at,uint32_t media_ts);
void xbb_rx_done(unsigned token,uint32_t at,uint32_t media_ts,
                 unsigned samples,unsigned rate,unsigned outcome,int depth);
void xbb_take(unsigned reason,uint32_t at,int depth);
void xbb_take_sleep_before(uint32_t at);
void xbb_take_sleep_after(uint32_t at);
void xbb_written(uint32_t at,unsigned duration_ms);
/* Success supplies 20 XBB5 and 15 XBB7T words, failures may supply NULL. */
void xbb_transport(unsigned at,unsigned generation,int rc,const unsigned *values);
#else
void byle_transport_init(void);
void byle_transport_begin(void);
void byle_transport_end(void);
void byle_transport_rx(void);
#define xbb_init() byle_transport_init()
#define xbb_begin(c,t) byle_transport_begin()
#define xbb_end(t,f) byle_transport_end()
#define xbb6_gate(p) ((void)0)
#define xbb6_tx_begin() ((void)0)
#define xbb6_tx_end(t,e) ((void)0)
#define xbb_transport(a,g,r,v) ((void)0)
#define xbb_queue(d,b) ((void)0)
#define xbb_write_before(t) ((void)0)
#define xbb_write_after(t,w,a) ((void)0)
#define xbb_sleep_before(t,d,b) ((void)0)
#define xbb_sleep_after(t,d,b) ((void)0)
#define xbb_decode(t) ((void)0)
#define xbb_frame_end() ((void)0)
#define xbb_rx_enter(c,t,s) 0U
#define xbb_rx_done(i,t,s,n,r,o,d) ((void)0)
#define xbb_take(r,t,d) ((void)0)
#define xbb_take_sleep_before(t) ((void)0)
#define xbb_take_sleep_after(t) ((void)0)
#define xbb_written(t,d) ((void)0)
#endif
#endif
