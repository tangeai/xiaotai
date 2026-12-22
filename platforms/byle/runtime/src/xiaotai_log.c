/* Fixed-capacity deferred product/SDK logging on BR28. */
#include "xiaotai_log.h"
#include <stdio.h>
#include <stdatomic.h>
#include "xiaotai_mem_diag.h"
#include "xiaotai_quiet_log.h"
#include "xiaotai_audio_blackbox.h"

#if XIAOTAI_QUIET_LOG
#include "xiaotai_build_identity.h"
/* Strong definitions replace the pinned system.a weak log outputs under LTO.
 * Do not override snprintf/sprintf/print: protocols also use those formatters. */
int printf(const char *fmt, ...) { (void)fmt; return 0; }
int puts(const char *s) { (void)s; return 0; }
int putchar(int c) { return c; }
void log_print(int level, const char *tag, const char *fmt, ...)
{ (void)level; (void)tag; (void)fmt; }
void log_putbyte(char c) { (void)c; }
void put_buf(const unsigned char *buf, int len) { (void)buf; (void)len; }
void put_u8hex(unsigned char n) { (void)n; }
void put_u16hex(unsigned short n) { (void)n; }
void put_u32hex(unsigned n) { (void)n; }
extern void xiaotai_quiet_boot_putbyte(char c);
void xiaotai_quiet_summary_text(const char *text)
{
    while (*text) xiaotai_quiet_boot_putbyte(*text++);
}
void xiaotai_quiet_boot_identity(void)
{
    static unsigned sent;
    if (sent) return;
    sent = 1;
    char text[80];
    int n = snprintf(text, sizeof(text), "[XBOOT] build=%u git=%s"
#if XIAOTAI_AUDIO_BLACKBOX
                     " profile=diagnostic diag=209"
#else
                     " profile=release"
#endif
                     "\n",
                     (unsigned)XIAOTAI_BUILD_NUMBER, XIAOTAI_BUILD_ID);
    if (n > 0 && (unsigned)n < sizeof(text))
        for (int i = 0; i < n; ++i) xiaotai_quiet_boot_putbyte(text[i]);
}
#endif

#define LOG_SLOTS 1U /*153: one bounded admission/physical observation slot*/
#define LOG_BYTES 256U
typedef struct { char text[LOG_BYTES]; } log_slot_t;
static log_slot_t s_xlog_slots[LOG_SLOTS];
/* BR28 atomics need non-mapped memory. Explicit init precedes publication. */
static atomic_uint s_xlog_states[LOG_SLOTS]
    __attribute__((used, section(".sram_spinlock_section")));
static atomic_uint s_xlog_dropped
    __attribute__((used, section(".sram_spinlock_section")));
static int s_xlog_level = XIAOTAI_LOG_INFO;
static int s_xlog_deferred;
static unsigned s_xlog_read_cursor;
static void diag_log_init(void);

int xiaotai_log_set_level(int level) {
    if (level < XIAOTAI_LOG_NONE || level > XIAOTAI_LOG_DEBUG) return -2;
    s_xlog_level = level;
    return 0;
}
int xiaotai_log_get_level(void) {
    return s_xlog_level;
}
void xiaotai_log_init_deferred(void) {
    unsigned i;
    if (s_xlog_deferred) return;
    for (i = 0; i < LOG_SLOTS; ++i) atomic_init(&s_xlog_states[i], 0);
    atomic_init(&s_xlog_dropped, 0);
    diag_log_init(); /* Orphan SRAM event states are not cleared by SDK BSS. */
    xbb_init(); /* Before any DAC callback is registered. */
    xiaotai_mem_init();
    s_xlog_read_cursor = 0;
    s_xlog_deferred = 1;
}
unsigned xiaotai_log_dropped(void) {
    return s_xlog_deferred ? atomic_load_explicit(&s_xlog_dropped, memory_order_relaxed) : 0;
}
static int log_publish(int level, const char *tag, const char *fmt, va_list args, int retryable) {
    /* Report admission to retrying publishers without formatting or queueing. */
    if (XIAOTAI_QUIET_LOG) return 1;
    unsigned i;
    if (level > xiaotai_log_get_level()) return 1;
    if (!s_xlog_deferred) {
        char text[LOG_BYTES];
        vsnprintf(text, sizeof(text), fmt, args);
        printf("[%s] %s", tag ? tag : "xiaotai", text);
        return 1;
    }
    for (i = 0; i < LOG_SLOTS; ++i) {
        unsigned free_state = 0;
        if (atomic_compare_exchange_strong_explicit(&s_xlog_states[i], &free_state, 1,
                memory_order_acquire, memory_order_relaxed)) {
            int n = snprintf(s_xlog_slots[i].text, LOG_BYTES, "[%s] ", tag ? tag : "xiaotai");
            unsigned offset = n < 0 ? 0U : ((unsigned)n < LOG_BYTES ? (unsigned)n : LOG_BYTES - 1U);
            vsnprintf(s_xlog_slots[i].text + offset, LOG_BYTES - offset, fmt, args);
            atomic_store_explicit(&s_xlog_states[i], 2, memory_order_release);
            return 1;
        }
    }
    if (!retryable) atomic_fetch_add_explicit(&s_xlog_dropped, 1, memory_order_relaxed);
    return 0;
}
void xiaotai_log_flush(void) {
    unsigned inspected, emitted = 0;
    if (!s_xlog_deferred) return;
    for (inspected = 0; inspected < LOG_SLOTS && emitted < 2U; ++inspected) {
        unsigned i = s_xlog_read_cursor;
        unsigned ready = 2;
        s_xlog_read_cursor = (s_xlog_read_cursor + 1U) % LOG_SLOTS;
        if (!atomic_compare_exchange_strong_explicit(&s_xlog_states[i], &ready, 3,
                memory_order_acquire, memory_order_relaxed)) continue;
        printf("%s", s_xlog_slots[i].text);
        atomic_store_explicit(&s_xlog_states[i], 0, memory_order_release);
        ++emitted;
    }
}
void xiaotai_log_write(int level, const char *tag, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_publish(level, tag, fmt, args, 0);
    va_end(args);
}
void bk_printf_raw_nonblock(int level, const char *tag, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_publish(level, tag, fmt, args, 0);
    va_end(args);
}

int xiaotai_log_try_write(int level, const char *tag, const char *fmt, ...) {
    va_list args;va_start(args,fmt);
    int accepted=log_publish(level,tag,fmt,args,1);
    va_end(args);return accepted;
}

#include "xiaotai_diag_log.inc"
#include "xiaotai_mem_diag.inc"
