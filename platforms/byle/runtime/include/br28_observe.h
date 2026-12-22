#ifndef BR28_OBSERVE_H
#define BR28_OBSERVE_H
#include <stdint.h>
/* BR28 fixed diagnostic ABI; no heap or logging inside library locks. */
typedef struct {
    uint32_t legacy, frames, bytes, both;
    uint32_t peak_frames, peak_bytes, peak_reserved, peak_charge;
    uint32_t queued, payload, reserved, charged;
    uint32_t pushes, pops, poll_gap, backlog_gap;
    uint32_t last_poll, poll_valid, had_backlog, sampled_ms;
} br28_queue_diag;
typedef struct {
    uint32_t created, exited, swept, joined, delete_errors, sweeping;
    uint32_t running, detached, done, zombie, scanned, truncated;
    char last_exit[32];
    char pending[4][32];
    uint32_t state[4];
} br28_thread_diag;
void xiaotai_br28_queue_observe(const void *, const br28_queue_diag *);
void byle_thread_diag_snapshot(br28_thread_diag *);
/* kind=1 RTC: a=wait,b=objects,c=timers,d=sockets,e=probe,f=callbacks.
 * kind=2 TX: a=preparation,b=send-items,c=sender/pacer/receiver tail.
 * kind=3 RX: a=recv,b=dispatch. All durations include preemption. */
typedef struct {
    uint32_t at, total, a, b, c, d, e, f, count, limited, late;
} br28_service_diag;
void xiaotai_br28_service_observe(unsigned, const void *, const br28_service_diag *);
void xiaotai_onboard_audio_diag_poll(void);
void xiaotai_br28_play_observe(uint32_t, uint32_t, uint32_t, uint32_t,
                              uint32_t, uint32_t, uint32_t, uint32_t);
/* Scoped inclusive elapsed times; lock/syscall/callback spans can overlap.
 * Coverage: SA locks in RTC/ICE/tgtrp adapter + tgtrp_mutex; sock.c syscalls;
 * session_on_frame callback. Vendor-internal locks remain inside syscall time. */
typedef struct {
    uint32_t kind,at,total,lock_ms,send_ms,recv_ms,cb_ms;
    uint32_t locks,sends,recvs,cbs,lock_max,io_max;
    const void *id,*lock_id;
    int io_fd,io_rc;
} br28_path_diag;
int byle_socket_readable(int);
void byle_path_begin(br28_path_diag *,unsigned,const void *);
void byle_path_end(br28_path_diag *);
void byle_path_note(unsigned,uint32_t,int,int,const void *);
int byle_path_mutex_lock(void *);
void xiaotai_br28_path_observe(const br28_path_diag *,uint32_t);

/* Exclusive substage elapsed time, fixed 4 active scopes + 4 product identities.
 * Same SA_GetTickCount/jiffies_msec clock on both cores; never CPU time.
 * Existing path/service diagnostic ABI is unchanged. */
#define BR28_SUB_STAGES 11U
typedef struct {
    const void *id;
    uint32_t kind,seq,at,total,ms[BR28_SUB_STAGES],hits[BR28_SUB_STAGES];
    uint32_t checks,core0,core1,moves,bad,wrap;
    uint32_t global_bad,global_cross,global_wrap,skips;
} br28_sub_diag;
uint32_t byle_sub_begin(unsigned,const void *);
void byle_sub_end(uint32_t);
unsigned byle_sub_stage(unsigned,unsigned);
void byle_sub_restore(unsigned,unsigned);
void xiaotai_br28_sub_observe(const br28_sub_diag *);

#endif
