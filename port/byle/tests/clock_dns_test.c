// SPDX-License-Identifier: MIT
#include "clock_dns_internal.h"
#include "mock_clock_dns.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <string.h>

static int64_t now;
static bool locked, full, core;
static unsigned requests;
static tcpip_callback_fn dispatch;
static void *queued;
static dns_found_callback answer;
static void *waiting;

int64_t xiaotai_time_us(void) { assert(!locked); return now; }
void spin_lock(unsigned *lock) { assert(!*lock && !locked); *lock = 1; locked = true; }
void spin_unlock(unsigned *lock) { assert(*lock && locked); *lock = 0; locked = false; }

err_t tcpip_try_callback(tcpip_callback_fn fn, void *arg)
{
    assert(!locked && !core);
    if (full) return ERR_MEM;
    dispatch = fn;
    queued = arg;
    return ERR_OK;
}

static void run_core(void *arg)
{
    core = true;
    dispatch(arg);
    core = false;
}

err_t dns_gethostbyname(const char *name, ip_addr_t *addr, dns_found_callback cb, void *arg)
{
    assert(core && !locked);
    ++requests;
    if (!strcmp(name, "cached")) { addr->addr = 42; return ERR_OK; }
    if (!strcmp(name, "full")) return ERR_MEM;
    if (!strcmp(name, "inline")) {
        const ip_addr_t ip = {51};
        cb(name, &ip, arg);
    } else {
        assert(!strcmp(name, "async"));
        waiting = arg;
        answer = cb;
    }
    return ERR_INPROGRESS;
}

int main(void)
{
    clock_servers_t servers = {.count = 4, .servers = {"async", "cached", "full", "inline"}};
    uint32_t ip = 123;
    const ip_addr_t valid = {77};
    assert(!byle_clock_dns_begin(&servers, 100) && !dispatch);
    byle_clock_dns_link(1);
    assert(!byle_clock_dns_begin(&servers, now) && !dispatch);
    clock_servers_t malformed = {.count = 1};
    assert(!byle_clock_dns_begin(&malformed, 100));
    memset(malformed.servers[0], 'x', sizeof(malformed.servers[0]));
    assert(!byle_clock_dns_begin(&malformed, 100));
    malformed.count = XIAOTAI_CLOCK_SERVERS_MAX + 1;
    assert(!byle_clock_dns_begin(&malformed, 100) && !dispatch);
    full = true;
    assert(!byle_clock_dns_begin(&servers, 100) && !dispatch);
    full = false;
    uint32_t first = byle_clock_dns_begin(&servers, 100);
    assert(first && !requests && !byle_clock_dns_begin(&servers, 100));
    servers.servers[1][0] = 'x';
    run_core(queued);
    assert(requests == 4);
    assert(byle_clock_dns_read(first, 0, &ip) == BYLE_DNS_PENDING && ip == 123);
    assert(byle_clock_dns_read(first, 2, &ip) == BYLE_DNS_FAILED && ip == 123);
    assert(byle_clock_dns_read(first, 1, &ip) == BYLE_DNS_READY && ip == 42);
    assert(byle_clock_dns_read(first, 3, &ip) == BYLE_DNS_READY && ip == 51);
    void *late = waiting;
    now = 100;
    answer("async", &valid, late);
    assert(byle_clock_dns_read(first, 0, &ip) == BYLE_DNS_FAILED && ip == 51);
    assert(byle_clock_dns_read(first, 1, &ip) == BYLE_DNS_FAILED);
    assert(byle_clock_dns_finish(first) && !byle_clock_dns_finish(first));

    servers.count = 1;
    uint32_t next = byle_clock_dns_begin(&servers, 200);
    assert(next && next != first);
    run_core(queued);
    answer("async", &valid, late);
    assert(byle_clock_dns_read(next, 0, &ip) == BYLE_DNS_PENDING);
    answer("async", NULL, waiting);
    assert(byle_clock_dns_read(next, 0, &ip) == BYLE_DNS_FAILED);
    assert(byle_clock_dns_finish(next));

    uint32_t old = byle_clock_dns_begin(&servers, 200);
    void *stale = queued;
    byle_clock_dns_link(0);
    assert(old && !byle_clock_dns_begin(&servers, 200));
    byle_clock_dns_link(2);
    uint32_t current = byle_clock_dns_begin(&servers, 200);
    run_core(stale);
    assert(requests == 5 && current && !byle_clock_dns_finish(old));
    run_core(queued);
    byle_clock_dns_link(2);
    answer("async", &valid, waiting);
    assert(byle_clock_dns_read(current, 0, &ip) == BYLE_DNS_READY && ip == 77);
    assert(byle_clock_dns_read(current, 1, &ip) == BYLE_DNS_FAILED);
    byle_clock_dns_link(3);
    assert(!byle_clock_dns_finish(current));
    assert(byle_clock_dns_read(current, 0, &ip) == BYLE_DNS_FAILED);
    current = byle_clock_dns_begin(&servers, 200);
    now = 200;
    run_core(queued);
    assert(requests == 6 && byle_clock_dns_finish(current) && !locked);

    current = byle_clock_dns_begin(&servers, 300);
    run_core(queued);
    late = waiting;
    byle_clock_dns_link(0);
    byle_clock_dns_link(4);
    next = byle_clock_dns_begin(&servers, 300);
    run_core(queued);
    answer("async", &valid, late);
    assert(!byle_clock_dns_finish(current));
    assert(byle_clock_dns_read(next, 0, &ip) == BYLE_DNS_PENDING);
    const ip_addr_t any = {0};
    answer("async", &any, waiting);
    answer("async", &valid, waiting); /* duplicate completion cannot change a terminal result */
    assert(byle_clock_dns_read(next, 0, &ip) == BYLE_DNS_FAILED && ip == 77);
    assert(byle_clock_dns_finish(next) && !locked);
}
