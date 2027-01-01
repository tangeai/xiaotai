// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdbool.h>

#define SOC_CPU_COPROC_NUM 3
#define portNUM_PROCESSORS 2
#define FPU_COPROC_IDX 0
#define HWLP_COPROC_IDX 1
#define PIE_COPROC_IDX 2

typedef struct { uint8_t *stack; } StaticTask_t;
typedef StaticTask_t *TaskHandle_t;
static StaticTask_t exiting, next, other;
static StaticTask_t *port_uxCoprocOwner[portNUM_PROCESSORS][SOC_CPU_COPROC_NUM];
static uint8_t original[256], *freed_ptr;

/* Compile the actual wrapper against local CPU and kernel hooks. */
#define XIAOTAI_COPROC_EXIT_TEST 1
#define SOC_CPU_HAS_FPU 1
#define SOC_CPU_HAS_HWLOOP 1
#define SOC_CPU_HAS_PIE 1
#define CSR_HWLP_STATE_REG 0x7f1
#define HWLP_OFF_STATE 0

typedef unsigned UBaseType_t;
static unsigned core, masked, disabled, masks, deletes;
static TaskHandle_t current = &exiting;
static TaskHandle_t deleted, caps_target;
static unsigned caps_deletes;

static UBaseType_t portSET_INTERRUPT_MASK_FROM_ISR(void)
{
    assert(!masked);
    ++masks;
    masked = 1;
    return 7;
}

static void portCLEAR_INTERRUPT_MASK_FROM_ISR(UBaseType_t saved)
{
    assert(saved == 7 && masked);
    masked = 0;
}

static int xPortGetCoreID(void) { assert(masked); return core; }
static TaskHandle_t xTaskGetCurrentTaskHandle(void) { return current; }

static void disable(unsigned slot)
{
    assert(masked && !port_uxCoprocOwner[core][slot]);
    assert(!(disabled & (1U << slot)));
    disabled |= 1U << slot;
}

static void rv_utils_disable_fpu(void) { disable(FPU_COPROC_IDX); }
static void rv_utils_disable_pie(void) { disable(PIE_COPROC_IDX); }
static void RV_WRITE_CSR(unsigned reg, unsigned state)
{
    assert(reg == CSR_HWLP_STATE_REG && state == HWLP_OFF_STATE);
    disable(HWLP_COPROC_IDX);
}

void __real_vTaskDelete(TaskHandle_t task)
{
    assert(!masked);
    ++deletes;
    deleted = task;
}

#include "../coproc_exit_guard.c"

void __real_vTaskDeleteWithCaps(TaskHandle_t task)
{
    assert(!masked);
    ++caps_deletes;
    caps_target = task;
    if (current && (!task || task == current)) {
        /* The original task must release its registers before IDF hands
         * deletion to a same-core helper, which calls vTaskDelete on the victim. */
        assert(!port_uxCoprocOwner[core][FPU_COPROC_IDX]);
        assert(!port_uxCoprocOwner[core][PIE_COPROC_IDX]);
        assert(disabled == 5U);
        TaskHandle_t victim = current;
        current = &next;
        __wrap_vTaskDelete(victim);
        current = victim;
    }
}

static void test_caps(TaskHandle_t task)
{
    disabled = masks = deletes = caps_deletes = 0;
    port_uxCoprocOwner[core][FPU_COPROC_IDX] = &exiting;
    port_uxCoprocOwner[core][PIE_COPROC_IDX] = &exiting;
    TaskHandle_t neighbor = task == &other ? &other : &next;
    port_uxCoprocOwner[core][HWLP_COPROC_IDX] = neighbor;
    port_uxCoprocOwner[1 - core][FPU_COPROC_IDX] = &other;
    __wrap_vTaskDeleteWithCaps(task);
    assert(caps_deletes == 1 && caps_target == task);
    assert(port_uxCoprocOwner[core][HWLP_COPROC_IDX] == neighbor);
    assert(port_uxCoprocOwner[1 - core][FPU_COPROC_IDX] == &other);
    if (task == &other) {
        assert(!masks && !disabled && !deletes);
        assert(port_uxCoprocOwner[core][FPU_COPROC_IDX] == &exiting);
        assert(port_uxCoprocOwner[core][PIE_COPROC_IDX] == &exiting);
    } else {
        assert(masks == 1 && deletes == 1 && deleted == &exiting);
    }
}

static void test_no_current_task(void)
{
    current = NULL;
    disabled = deletes = caps_deletes = 0;
    port_uxCoprocOwner[core][FPU_COPROC_IDX] = NULL;
    port_uxCoprocOwner[core][PIE_COPROC_IDX] = &other;
    __wrap_vTaskDelete(NULL);
    __wrap_vTaskDeleteWithCaps(NULL);
    assert(!masked && !disabled && deletes == 1 && !deleted);
    assert(caps_deletes == 1 && !caps_target);
    assert(port_uxCoprocOwner[core][PIE_COPROC_IDX] == &other);
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static enum { START, SWAPPED, RECLAIMING, SAVED } phase;

/* The atomic exchange has already removed the old owner when the idle
 * task restores pxStack. Pause in _reclaim_reent until the late save. */
static void *core1_idle(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&lock);
    while (phase != SWAPPED) pthread_cond_wait(&changed, &lock);
    exiting.stack = original;
    for (unsigned i = 0; i < SOC_CPU_COPROC_NUM; ++i) {
        if (port_uxCoprocOwner[0][i] == &exiting) port_uxCoprocOwner[0][i] = NULL;
    }
    phase = RECLAIMING;
    pthread_cond_signal(&changed);
    while (phase != SAVED) pthread_cond_wait(&changed, &lock);
    freed_ptr = exiting.stack; /* vPortFreeStack */
    pthread_mutex_unlock(&lock);
    return NULL;
}

static void replay(bool guarded, TaskHandle_t task)
{
    phase = START;
    exiting.stack = original;
    port_uxCoprocOwner[0][FPU_COPROC_IDX] = &exiting;
    port_uxCoprocOwner[0][HWLP_COPROC_IDX] = &other;
    port_uxCoprocOwner[0][PIE_COPROC_IDX] = &exiting;
    port_uxCoprocOwner[1][FPU_COPROC_IDX] = &other;
    disabled = masks = deletes = 0;
    if (guarded) __wrap_vTaskDelete(task);
    else __real_vTaskDelete(task);
    assert(deletes == 1 && deleted == task);
    assert(masks == (unsigned)guarded && disabled == (guarded ? 5U : 0U));
    assert(port_uxCoprocOwner[0][HWLP_COPROC_IDX] == &other);
    assert(port_uxCoprocOwner[1][FPU_COPROC_IDX] == &other);
    pthread_t idle;
    assert(!pthread_create(&idle, NULL, core1_idle, NULL));
    pthread_mutex_lock(&lock);
    /* Core 0: pxPortUpdateCoprocOwner swaps before pxPortGetCoprocArea. */
    StaticTask_t *former = port_uxCoprocOwner[0][FPU_COPROC_IDX];
    port_uxCoprocOwner[0][FPU_COPROC_IDX] = &next;
    phase = SWAPPED;
    pthread_cond_signal(&changed);
    while (phase != RECLAIMING) pthread_cond_wait(&changed, &lock);
    if (former) former->stack += 33 * sizeof(uint32_t); /* F0..31 + FCSR */
    phase = SAVED;
    pthread_cond_signal(&changed);
    pthread_mutex_unlock(&lock);
    assert(!pthread_join(idle, NULL));
}

int main(void)
{
    replay(false, NULL);
    assert(freed_ptr == original + 132);
    replay(true, NULL);
    assert(freed_ptr == original);
    replay(true, &exiting);
    assert(freed_ptr == original);

    core = 1;
    disabled = masks = deletes = 0;
    for (unsigned i = 0; i < SOC_CPU_COPROC_NUM; ++i)
        port_uxCoprocOwner[core][i] = &exiting;
    port_uxCoprocOwner[0][PIE_COPROC_IDX] = &other;
    __wrap_vTaskDelete(&other);
    assert(deletes == 1 && deleted == &other && !disabled && !masks);
    assert(port_uxCoprocOwner[0][PIE_COPROC_IDX] == &other);
    __wrap_vTaskDelete(NULL);
    assert(deletes == 2 && !deleted && disabled == 7 && masks == 1);
    assert(port_uxCoprocOwner[0][PIE_COPROC_IDX] == &other);
    test_caps(NULL);
    test_caps(&exiting);
    test_caps(&other);
    test_no_current_task();
    return 0;
}
