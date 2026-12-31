// SPDX-License-Identifier: MIT
#include "host_stack.h"

#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#ifndef __APPLE__
#include <ucontext.h>
#endif
#include <unistd.h>

#define STACK_BYTES (64U * 1024U)
#define FILL_BYTE 0xA5U

typedef struct {
    void (*run)(void *);
    void *ctx;
    bool returned;
} measurement_t;

static _Thread_local measurement_t *current;

static void measure_entry(void)
{
    current->run(current->ctx);
    current->returned = true;
}

#ifdef __APPLE__
// Darwin deprecated ucontext. Keep the same thread and TLS, switching only
// SP for the callback. Save the caller frame on the original stack.
extern void host_on_stack(void *top, void (*entry)(void));
#if defined(__aarch64__)
__asm__(".text\n.p2align 2\n_host_on_stack:\n"
        "stp x29, x30, [sp, #-16]!\n"
        "mov x29, sp\n"
        "mov sp, x0\n"
        "blr x1\n"
        "mov sp, x29\n"
        "ldp x29, x30, [sp], #16\n"
        "ret\n");
#elif defined(__x86_64__)
__asm__(".text\n_host_on_stack:\n"
        "pushq %rbp\n"
        "movq %rsp, %rbp\n"
        "movq %rdi, %rsp\n"
        "callq *%rsi\n"
        "leave\n"
        "retq\n");
#else
#error "unsupported architecture"
#endif
#else
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static bool run_on_stack(unsigned char *stack, measurement_t *measurement)
{
    ucontext_t caller, alternate;
    if (getcontext(&alternate) != 0) return false;
    alternate.uc_stack = (stack_t){.ss_sp = stack, .ss_size = STACK_BYTES};
    alternate.uc_link = &caller;
    makecontext(&alternate, measure_entry, 0);
    current = measurement;
    const bool swapped = swapcontext(&caller, &alternate) == 0;
    current = NULL;
    return swapped && measurement->returned;
}
#endif

bool xiaotai_host_stack_measure(void (*run)(void *), void *ctx, size_t *used)
{
    if (!run || !used || current) return false;
    const long system_page = sysconf(_SC_PAGESIZE);
    if (system_page <= 0 || STACK_BYTES % (size_t)system_page != 0) return false;
    const size_t page = (size_t)system_page;
    const size_t length = STACK_BYTES + 2 * page;
    unsigned char *mapping = mmap(NULL, length, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) return false;
    unsigned char *stack = mapping + page;
    measurement_t measurement = {.run = run, .ctx = ctx};
    bool ok = false;
    if (mprotect(stack, STACK_BYTES, PROT_READ | PROT_WRITE) == 0) {
        memset(stack, FILL_BYTE, STACK_BYTES);
#ifdef __APPLE__
        current = &measurement;
        host_on_stack(stack + STACK_BYTES, measure_entry);
        current = NULL;
        ok = measurement.returned;
#else
        ok = run_on_stack(stack, &measurement);
#endif
        if (ok) {
            /* Supported POSIX hosts use a downward-growing stack. */
            size_t low = 0;
            while (low < STACK_BYTES && stack[low] == FILL_BYTE) ++low;
            *used = STACK_BYTES - low;
        }
    }
    (void)munmap(mapping, length);
    return ok;
}
