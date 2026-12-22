/* Minimal RTC/UART state for production. No periodic worker, event history,
 * memory polling, or diagnostic DAC callback. The SDK owns DAC resumption. */
#include "byle_ordered_word.h"
#include "byle_rtc_task.h"
#include "xiaotai_guard203.h"
#define XBB_NATIVE 1
#define XBB_STORAGE __attribute__((section(".sram_spinlock_section")))
#define XBB_CLOCK() jiffies_msec()

static xbb_word x4_active XBB_STORAGE;
static xbb_word dq196[1] XBB_STORAGE;
static xbb_word x7_owner, x7_phase;
static unsigned generation;
static void x7_inc(xbb_word *p) { (void)p; }

#include "xiaotai_diag191.inc"
#include "xiaotai_tx197.inc"

__attribute__((noinline)) int br28_rx203_allow(unsigned bytes)
{
    return rx203_admit(byle_get_free_physical_bytes(), bytes);
}

#ifdef XIAOTAI_K_PACE
static unsigned rc_mode;
#endif
void byle_transport_init(void)
{
    xbb_store(&x4_active, 0);
    xbb_store(dq196, 0);
#ifdef XIAOTAI_K_PACE
    xk_init();
#endif
    x195d_init();
}

void byle_transport_end(void)
{
#ifdef XIAOTAI_K_PACE
    xk_end();
#endif
    xbb_store(&x4_active, 0);
    xbb_store(&x7_owner, 0);
}

void byle_transport_begin(void)
{
    extern unsigned x195_seq(void);
    extern unsigned x196_paced(void);
    byle_transport_end();
    xbb_store(&x7_phase, 0);
    xbb_store(dq196, x196_paced() ? x195_seq() : 0);
    reset197();
#ifdef XIAOTAI_K_PACE
    extern unsigned x195q_mode(void);
    extern int x195_is_wechat(void);
    rc_mode=x195q_mode();
    xk_begin(xbb_load(dq196),rc_mode==7 && x195_is_wechat());
#endif
    if (++generation == 0) ++generation;
    xbb_store(&x4_active, generation);
}

/* The downlink callback identifies the audio task without a library hook. */
static void x7_audio(unsigned id)
{
    unsigned key = X7_SELF();
    if (key && id && id == xbb_load(&x4_active)) xbb_store(&x7_owner, key);
}

void byle_transport_rx(void)
{
    x7_audio(xbb_load(&x4_active));
}

__attribute__((noinline)) unsigned xbb7_stage(unsigned phase)
{
    unsigned owner = xbb_load(&x7_owner);
    if (!owner || X7_SELF() != owner) return 0;
    if (phase == 7) seen197 = xbb_load(&posted197);
    if (phase == 5) postpoll197 = 1;
    unsigned prev = phase == 1 ? 0 : xbb_load(&x7_phase);
    xbb_store(&x7_phase, phase == 14 ? 4 : phase);
    return (phase << 8) | prev;
}

__attribute__((noinline)) void xbb7_restore(unsigned token)
{
    if (!token || X7_SELF() != xbb_load(&x7_owner)) return;
    if ((token >> 8) == 5) postpoll197 = 0;
    xbb_store(&x7_phase, token & 255U);
}

__attribute__((noinline)) void xbb9_note(unsigned kind, unsigned n)
{
    if (xbb_load(&x4_active)) wifi197(kind, n);
}
