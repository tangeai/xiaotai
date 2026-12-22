#include "../runtime/include/xiaotai_start209.h"
/* Task context only. The critical section protects plain ring metadata.
 * Never format, take another lock, or touch the UART in a producer. */
#include "xiaotai_handoff202.h"
typedef struct {
    const char *event;
    unsigned ms, generation;
    int value;
    unsigned short pages, low;
    unsigned heap;
} x202_record;
#define X202_ROWS 24U
static struct {
    x202_record row[X202_ROWS];
    unsigned head, count, dropped, seq, low, due;
} x202;

#ifdef XIAOTAI_203D1
/* One writer (net_rx). Aggregate outside the UART ISR and across calls,
 * even if a transition has already detached the audio black box. */
static xbb_word rx203_low XBB_STORAGE, rx203_drop XBB_STORAGE;
static xbb_word rx203_total XBB_STORAGE, rx203_block XBB_STORAGE;
__attribute__((noinline)) int br28_rx203_allow(unsigned bytes)
{
    unsigned physical=byle_get_free_physical_bytes();
    unsigned sample=(physical>>7)+1U, prev=xbb_load(&rx203_low);
    xbb_store(&rx203_total,xbb_load(&rx203_total)+1);
    if(!prev || sample<prev)xbb_store(&rx203_low,sample);
    if(rx203_admit(physical,bytes))return 1;
    x209_uart(X9_DENY,1);
    xbb_store(&rx203_block,bytes);
    xbb_store(&rx203_drop,xbb_load(&rx203_drop)+1);
    return 0;
}
void x203_rx_checkpoint(unsigned now)
{
    static unsigned due, last, last_low;
    unsigned n=xbb_load(&rx203_drop), lo=xbb_load(&rx203_low);
    if(!lo || (int32_t)(now-due)<0)return;
    if(last==n && last_low==lo)return;
    due=now+1000U;
    if(n!=last)X202("rx_skip",n,(int)xbb_load(&rx203_block));
    X202("rx_min",xbb_load(&rx203_total),(int)lo-1);
    last=n;last_low=lo;
}
#endif

static unsigned x202_pages(void)
{
    return byle_get_free_physical_bytes() / 128U;
}

void x202_note(const char *event, unsigned generation, int value)
{
    unsigned now = rtos_get_time();
    unsigned pages = x202_pages(), heap = rtos_get_free_heap_size();
    unsigned token = rtos_enter_critical();
    if (x202.count == X202_ROWS) {
        ++x202.dropped;
    } else {
        unsigned low = x202.low && x202.low - 1U < pages ? x202.low - 1U : pages;
        x202.row[(x202.head + x202.count) % X202_ROWS] =
            (x202_record){event, now, generation, value, pages, low, heap};
        ++x202.count;
        x202.low = 0;
    }
    rtos_exit_critical(token);
}

static void x202_emit_owned(void);

/* One row per control turn at most. Keep rows while the XBB worker prints.
 * Low is the sampled minimum since the previous row, including this event. */
void x202_poll(unsigned now)
{
    if ((int)(now - x202.due) < 0) return;
    x202.due = now + 50U;
    unsigned sample = x202_pages() + 1U;
    /* Save the first low-page crossing even if no later call event arrives. */
    static unsigned warned;
    if (!warned && sample <= 128U) {
        warned = 1;
        x202_note("low_pages", 0, (int)sample - 1);
    } else if (sample > 160U) {
        warned = 0;
    }
    unsigned token = rtos_enter_critical();
    if (!x202.low || sample < x202.low) x202.low = sample;
    unsigned count = x202.count;
    rtos_exit_critical(token);
#ifdef XIAOTAI_RPC208D1
    if (!count) {
        extern int rpc208_pending(void);
        extern int rpc208_pop(char *,unsigned);
        static unsigned next;
        if ((int)(now-next)>=0 && (x209_pending() || rpc208_pending()) && d193_claim()) {
            char line[200];
            int n=x209_pending()?x209_pop(line,sizeof line):rpc208_pop(line,sizeof line);
            d193_emit(line,n,sizeof line);
            next=now+200;
            d193_release();
        }
        return;
    }
#endif
    if (!count || !d193_claim()) return;
    x202_emit_owned();
    d193_release();
}
static void x202_emit_owned(void)
{
    unsigned token = rtos_enter_critical();
    if (!x202.count) {rtos_exit_critical(token);return;}
    x202_record row = x202.row[x202.head];
    unsigned lost = x202.dropped;
    x202.head = (x202.head + 1U) % X202_ROWS;
    --x202.count;
    rtos_exit_critical(token);
    char line[128];
    int n = snprintf(line, sizeof(line), "[X202D] %u %u %s g=%u v=%d p=%u low=%u h=%u lost=%u\n",
                     ++x202.seq, row.ms, row.event, row.generation, row.value,
                     (unsigned)row.pages, (unsigned)row.low, row.heap, lost);
    d193_emit(line, n, sizeof(line));
}
