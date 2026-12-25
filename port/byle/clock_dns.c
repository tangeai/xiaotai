// SPDX-License-Identifier: MIT
/* Only the TCP/IP thread touches the Wi-Fi resolver. The clock caller
 * never waits on the core lock or gives lwIP a pointer into its stack. */
#ifdef XIAOTAI_BYLE_DNS_SDK_HEADER
#include XIAOTAI_BYLE_DNS_SDK_HEADER
#else
#include "os/os_api.h"
#include "system/spinlock.h"
#include "lwip/dns.h"
#include "lwip/tcpip.h"

#if NO_SYS || !LWIP_DNS || !LWIP_IPV4 || LWIP_IPV6
#error The BR28 time resolver needs the SDK IPv4 TCP/IP thread
#endif
_Static_assert(sizeof(ip_addr_t) == 4, "Wi-Fi DNS address ABI");
#endif

#include "clock_dns_internal.h"
#include "xiaotai/port/os.h"
#include <string.h>

typedef struct {
    char name[XIAOTAI_CLOCK_NAME_MAX];
    byle_dns_state_t state;
    uint32_t ipv4;
} query_t;

static DEFINE_SPINLOCK(s_lock);
static query_t s_queries[XIAOTAI_CLOCK_SERVERS_MAX];
static uint32_t s_link, s_batch, s_last;
static size_t s_count;
static int64_t s_deadline;

void byle_clock_dns_link(uint32_t generation)
{
    spin_lock(&s_lock);
    if (s_link != generation) s_batch = 0;
    s_link = generation;
    spin_unlock(&s_lock);
}

bool byle_clock_dns_finish(uint32_t batch)
{
    spin_lock(&s_lock);
    const bool active = batch && batch == s_batch;
    if (active) s_batch = 0;
    spin_unlock(&s_lock);
    return active;
}

static void complete(const char *name, const ip_addr_t *address, void *arg)
{
    (void)name;
    const int64_t now = xiaotai_time_us();
    spin_lock(&s_lock);
    const uint32_t index = (uint32_t)(uintptr_t)arg - s_batch;
    if (s_batch && index < s_count && now < s_deadline) {
        query_t *query = &s_queries[index];
        if (query->state == BYLE_DNS_PENDING) {
            query->ipv4 = address ? address->addr : 0;
            query->state = query->ipv4 && query->ipv4 != UINT32_MAX ? BYLE_DNS_READY : BYLE_DNS_FAILED;
        }
    }
    spin_unlock(&s_lock);
}

static void resolve(void *arg)
{
    const uint32_t batch = (uint32_t)(uintptr_t)arg;
    for (size_t i = 0; i < XIAOTAI_CLOCK_SERVERS_MAX; ++i) {
        char name[XIAOTAI_CLOCK_NAME_MAX];
        const int64_t now = xiaotai_time_us();
        spin_lock(&s_lock);
        const bool live = batch == s_batch && i < s_count && now < s_deadline;
        if (live) memcpy(name, s_queries[i].name, sizeof(name));
        spin_unlock(&s_lock);
        if (!live) break;

        /* The pinned resolver copies the name before returning INPROGRESS.
         * A cache hit returns the address directly without a callback. */
        void *ticket = (void *)(uintptr_t)(batch + i);
        ip_addr_t address;
        const err_t result = dns_gethostbyname(name, &address, complete, ticket);
        if (result != ERR_INPROGRESS)
            complete(name, result == ERR_OK ? &address : NULL, ticket);
    }
}

uint32_t byle_clock_dns_begin(const clock_servers_t *servers, int64_t deadline_us)
{
    if (!servers || !servers->count || servers->count > XIAOTAI_CLOCK_SERVERS_MAX) return 0;
    for (size_t i = 0; i < servers->count; ++i) {
        const char *name = servers->servers[i];
        if (!*name || !memchr(name, 0, XIAOTAI_CLOCK_NAME_MAX)) return 0;
    }
    if (deadline_us <= xiaotai_time_us()) return 0;

    spin_lock(&s_lock);
    /* Reserve disjoint ticket ranges. Never recycle a late callback's ID. */
    if (!s_link || s_batch || s_last > UINT32_MAX - XIAOTAI_CLOCK_SERVERS_MAX) {
        spin_unlock(&s_lock);
        return 0;
    }
    const uint32_t batch = s_last + 1;
    s_last += XIAOTAI_CLOCK_SERVERS_MAX;
    s_batch = batch;
    s_deadline = deadline_us;
    s_count = servers->count;
    for (size_t i = 0; i < s_count; ++i) {
        memcpy(s_queries[i].name, servers->servers[i], XIAOTAI_CLOCK_NAME_MAX);
        s_queries[i].state = BYLE_DNS_PENDING;
    }
    spin_unlock(&s_lock);

    if (tcpip_try_callback(resolve, (void *)(uintptr_t)batch) == ERR_OK) return batch;
    byle_clock_dns_finish(batch);
    return 0;
}

byle_dns_state_t byle_clock_dns_read(uint32_t batch, size_t index, uint32_t *ipv4)
{
    if (!batch || !ipv4) return BYLE_DNS_FAILED;
    const int64_t now = xiaotai_time_us();
    byle_dns_state_t state = BYLE_DNS_FAILED;
    spin_lock(&s_lock);
    if (batch == s_batch && index < s_count && now < s_deadline) {
        state = s_queries[index].state;
        if (state == BYLE_DNS_READY) *ipv4 = s_queries[index].ipv4;
    }
    spin_unlock(&s_lock);
    return state;
}
