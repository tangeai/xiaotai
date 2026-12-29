#include "tirtc_video_vpu_diag.h"
#if TIRTC_VIDEO_VPU_DIAGNOSTICS || TIRTC_VIDEO_VPU_YIELD_ENABLE
#include "FreeRTOS.h"
#include "task.h"
#include "liot_os.h"
#include "liot_log.h"
#include <stdbool.h>
#include <string.h>

/* Native F9D_D 1.7.0 archive ABI, verified at the relocation and executable
 * call sites. These are linker wrappers, never fixed-address calls.
 * Only the original vendor code acquires/releases/selects the VPU. */
extern void __real_Video_VpuLock(void);
extern uint32_t __real_SIPC_ResLock(uint32_t resource);
#define VPU_RESOURCE 6U
#define VPU_YIELD_BUDGET 8U
#define VPU_TUNED_YIELD_BUDGET 1U
#define VPU_REPORT_MS 5000U
static TaskHandle_t s_worker;
static uint32_t s_generation, s_report_tick;
static tirtc_vpu_snapshot_t s_stats;
static struct {
    uint32_t depth, began, failed, yields, yield_ms, reserved;
} s_lock;


#if !defined(__arm__) && !defined(__thumb__)
#error "VPU lock adapter requires the audited ARM target"
#endif
static uint32_t read_ipsr(void) { uint32_t v; __asm volatile("mrs %0, ipsr":"=r"(v)); return v; }
static uint32_t read_primask(void) { uint32_t v; __asm volatile("mrs %0, primask":"=r"(v)); return v; }
static uint32_t read_basepri(void) { uint32_t v; __asm volatile("mrs %0, basepri":"=r"(v)); return v; }
#define READ_IPSR() read_ipsr()
#define READ_PRIMASK() read_primask()
#define READ_BASEPRI() read_basepri()

static bool worker_context(void)
{
    TaskHandle_t worker = s_worker;
    if (!worker || READ_IPSR() || READ_PRIMASK() || READ_BASEPRI()) return false;
    if (xTaskGetCurrentTaskHandle() != worker) return false;
    return xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
}
static uint32_t stamp(void) { return liot_rtos_get_running_time(); }

void tirtc_vpu_worker_start(void)
{
    /* Registered by task() itself, before the creator publishes s_task. */
    if (!READ_IPSR() && !READ_PRIMASK() && !READ_BASEPRI() &&
        xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && !s_worker)
        s_worker = xTaskGetCurrentTaskHandle();
}
void tirtc_vpu_session_begin(uint32_t owner, uint32_t generation)
{
    if (!generation || !worker_context()) return;
    liot_rtos_enter_critical();
    if (s_lock.depth) { ++s_stats.stale; liot_rtos_exit_critical(); return; }
    memset(&s_stats, 0, sizeof(s_stats));
    s_generation = generation; s_stats.generation = generation; s_stats.owner = owner;
    s_report_tick = stamp();
    liot_rtos_exit_critical();
}
void tirtc_vpu_snapshot(tirtc_vpu_snapshot_t *out)
{
    if (!out) return;
    liot_rtos_enter_critical();
    *out = s_stats; out->tick = stamp();
    out->in_flight = s_lock.depth ? 1U : 0U;
    out->pending_failed = s_lock.failed; out->pending_yields = s_lock.yields;
    liot_rtos_exit_critical();
}
void __wrap_Video_VpuLock(void)
{
    if (!s_generation || !worker_context()) { __real_Video_VpuLock(); return; }
    liot_rtos_enter_critical();
    if (s_lock.depth) {
        ++s_lock.depth; ++s_stats.reentry;
        liot_rtos_exit_critical();
        __real_Video_VpuLock();
        liot_rtos_enter_critical(); --s_lock.depth; liot_rtos_exit_critical();
        return;
    }
    s_lock.depth = 1U; s_lock.began = stamp();
    s_lock.failed = s_lock.yields = s_lock.yield_ms = s_lock.reserved = 0U;
    liot_rtos_exit_critical();
    __real_Video_VpuLock();
    liot_rtos_enter_critical();
    uint32_t elapsed = stamp() - s_lock.began;
    ++s_stats.lock_n; s_stats.failed += s_lock.failed; s_stats.yields += s_lock.yields;
    s_stats.yield_ms += s_lock.yield_ms; s_stats.lock_ms += elapsed;
    if (elapsed > s_stats.lock_max) s_stats.lock_max = elapsed;
    memset(&s_lock, 0, sizeof(s_lock));
    liot_rtos_exit_critical();
}
uint32_t __wrap_SIPC_ResLock(uint32_t resource)
{
    /* Exactly one real hardware call. Zero has acquired the resource:
     * never delay/retry/release it. No register selection is reproduced. */
    uint32_t result = __real_SIPC_ResLock(resource);
    if (!result || resource != VPU_RESOURCE || !s_generation ||
        s_lock.depth != 1U || !worker_context()) return result;
    liot_rtos_enter_critical(); ++s_lock.failed;
#if TIRTC_VIDEO_VPU_YIELD_ENABLE
    bool wait = s_lock.reserved < VPU_YIELD_BUDGET;
    if (wait) ++s_lock.reserved;
#endif
    liot_rtos_exit_critical();
#if TIRTC_VIDEO_VPU_YIELD_ENABLE
    if (wait) {
        if (worker_context()) {
            uint32_t began = stamp();
            liot_rtos_task_sleep_ms(1U);
            liot_rtos_enter_critical();
            ++s_lock.yields; s_lock.yield_ms += stamp() - began;
            liot_rtos_exit_critical();
        } else {
            liot_rtos_enter_critical(); --s_lock.reserved; liot_rtos_exit_critical();
        }
    }
#endif
    return result;
}
tirtc_vpu_stage_t tirtc_vpu_stage_begin(uint32_t kind)
{
    tirtc_vpu_stage_t token = {0, kind, 0};
    if (kind >= TIRTC_VPU_STAGE_COUNT || !s_generation || !worker_context()) return token;
    token.generation = s_generation; token.tick = stamp(); return token;
}
void tirtc_vpu_stage_end(tirtc_vpu_stage_t token)
{
    if (!token.generation || !worker_context()) return;
    liot_rtos_enter_critical();
    if (token.generation != s_generation || token.kind >= TIRTC_VPU_STAGE_COUNT) ++s_stats.stale;
    else {
        uint32_t elapsed = stamp() - token.tick, *n, *ms, *maximum;
        if (token.kind == TIRTC_VPU_ENCODE) { n=&s_stats.enc_n; ms=&s_stats.enc_ms; maximum=&s_stats.enc_max; }
        else if (token.kind == TIRTC_VPU_INFO) { n=&s_stats.info_n; ms=&s_stats.info_ms; maximum=&s_stats.info_max; }
        else { n=&s_stats.line_n; ms=&s_stats.line_ms; maximum=&s_stats.line_max; }
        ++*n; *ms += elapsed; if (elapsed > *maximum) *maximum = elapsed;
    }
    liot_rtos_exit_critical();
}
void tirtc_vpu_report(uint32_t generation, unsigned final)
{
#if TIRTC_VIDEO_VPU_DIAGNOSTICS
    if (!worker_context() || !generation || generation != s_generation) return;
    uint32_t now = stamp();
    if (!final && (uint32_t)(now - s_report_tick) < VPU_REPORT_MS) return;
    s_report_tick = now;
    tirtc_vpu_snapshot_t p; tirtc_vpu_snapshot(&p);
    liot_trace("[VIDEO-VPU] tick=%lu gen=%lu owner=%lu final=%u lock_n=%lu failed=%lu yields=%lu yield_ms=%lu lock_ms=%lu lock_max=%lu in_flight=%lu pending_failed=%lu pending_yields=%lu enc_n=%lu enc_ms=%lu enc_max=%lu info_n=%lu info_ms=%lu info_max=%lu line_n=%lu line_ms=%lu line_max=%lu reentry=%lu stale=%lu\r\n",
        (unsigned long)p.tick,(unsigned long)p.generation,(unsigned long)p.owner,final,
        (unsigned long)p.lock_n,(unsigned long)p.failed,(unsigned long)p.yields,(unsigned long)p.yield_ms,
        (unsigned long)p.lock_ms,(unsigned long)p.lock_max,(unsigned long)p.in_flight,
        (unsigned long)p.pending_failed,(unsigned long)p.pending_yields,
        (unsigned long)p.enc_n,(unsigned long)p.enc_ms,(unsigned long)p.enc_max,
        (unsigned long)p.info_n,(unsigned long)p.info_ms,(unsigned long)p.info_max,
        (unsigned long)p.line_n,(unsigned long)p.line_ms,(unsigned long)p.line_max,
        (unsigned long)p.reentry,(unsigned long)p.stale);
#else
    (void)generation; (void)final;
#endif
}
void tirtc_vpu_session_end(uint32_t generation)
{
    if (!worker_context() || !generation || generation != s_generation) return;
    liot_rtos_enter_critical();
    if (s_lock.depth) { ++s_stats.stale; liot_rtos_exit_critical(); return; }
    liot_rtos_exit_critical();
    tirtc_vpu_report(generation, 1U);
    liot_rtos_enter_critical();
    if (!s_lock.depth) s_generation = 0U;
    liot_rtos_exit_critical();
}
#endif
