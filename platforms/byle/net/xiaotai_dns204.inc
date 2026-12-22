/* 204D2: SDK netTask installs the resolver list once after Init_LwIP.
 * The product uses lwIP's DNS/cache. A timeout only retires our waiter.
 * A late lwIP callback holds an integer ticket, never a task stack pointer.
 * All slot and resolver operations run under the lwIP core lock, including
 * dns_found_callback (tcpip_thread or a synchronous completion). */
enum { D2_NETWORK = 1, D2_GATEWAY, D2_ALI, D2_114, D2_GOOGLE };
typedef struct { ip_addr_t ip; unsigned origin; } d2_server;
typedef struct { unsigned ticket; ip_addr_t ip; int done; } d2_waiter;
static d2_server resolvers[DNS_MAX_SERVERS];
static unsigned resolver_count, primary, next_ticket;
static d2_waiter waiters[4];
static atomic_uint installed;

static void add_server(ip_addr_t ip, unsigned origin)
{
    if (!ip.addr || ip.addr == 0xffffffffU || resolver_count >= DNS_MAX_SERVERS) return;
    for (unsigned i = 0; i < resolver_count; ++i)
        if (resolvers[i].ip.addr == ip.addr) return;
    resolvers[resolver_count++] = (d2_server){ip,origin};
}

static void publish_servers(void)
{
    ip_addr_t empty = {0};
    for (unsigned i = 0; i < DNS_MAX_SERVERS; ++i)
        dns_setserver(i, i < resolver_count ?
            &resolvers[(primary+i) % resolver_count].ip : &empty);
}

void xiaotai_net_setup_dns(void)
{
    unsigned epoch = xiaotai_net_dhcp_generation();
    if (!epoch || !netif_default) return;
    LOCK_TCPIP_CORE();
    /* The vendor seeds 121.86.65.35 in Init_LwIP. It isn't a lease option.
     * Keep unrecognised, nonzero resolver entries, excluding our previous
     * list on reconnection. The 24-byte BK7238 reply has no DNS field. */
    ip_addr_t seed, ip;
    IP_ADDR4(&seed,121,86,65,35);
    ip_addr_t supplied[DNS_MAX_SERVERS];
    unsigned n = 0;
    for (unsigned i = 0; i < DNS_MAX_SERVERS; ++i) {
        const ip_addr_t *given = dns_getserver(i);
        if (!given || !given->addr || given->addr == seed.addr) continue;
        unsigned old = 0;
        while (old < resolver_count && resolvers[old].ip.addr != given->addr) ++old;
        if (old == resolver_count || resolvers[old].origin == D2_NETWORK)
            supplied[n++] = *given;
    }
    primary = resolver_count = 0;
    for (unsigned i=0; i<n; ++i) add_server(supplied[i], D2_NETWORK);
    if (netif_default) add_server(*netif_ip4_gw(netif_default), D2_GATEWAY);
    IP_ADDR4(&ip,223,5,5,5); add_server(ip, D2_ALI);
    IP_ADDR4(&ip,114,114,114,114); add_server(ip, D2_114);
    IP_ADDR4(&ip,8,8,8,8); add_server(ip, D2_GOOGLE);
    publish_servers();
    unsigned origin = resolvers[primary].origin;
    atomic_store(&installed, epoch);
    UNLOCK_TCPIP_CORE();
    X202("net_resolver", epoch, origin);
}

bool xiaotai_net_ip_current(void)
{
    unsigned epoch = atomic_load(&installed);
    return epoch && epoch == xiaotai_net_dhcp_generation() && xiaotai_net_link_ready();
}

void xiaotai_net_lost(void)
{
    atomic_store(&installed, 0U);
}

static void dns_complete204(const char *name, const ip_addr_t *answer, void *arg)
{
    (void)name;
    unsigned ticket = (unsigned)(uintptr_t)arg;
    d2_waiter *slot = &waiters[ticket & 3U];
    if (ticket && slot->ticket == ticket) {
        if (answer) slot->ip = *answer;
        slot->done = answer && answer->addr ? 1 : -1;
    }
}

/* Stages 1/2 are NTP, 3 HTTP, 4 MQTT. DNS runs outside the audio paths.
 * Only a failed primary still belonging to this link may rotate the list.
 * Successful numeric lookups never enter the asynchronous resolver. */
int xiaotai_net_resolve(const char *host, uint16_t port, struct sockaddr_in *result,
                        unsigned stage, unsigned timeout_ms)
{
    ip_addr_t ip = {0};
    unsigned epoch = atomic_load(&installed);
    if (!host || !result || !epoch || !timeout_ms) return -1;
    if (ip4addr_aton(host, &ip)) goto resolved;
    uint32_t start = rtos_get_time();
    LOCK_TCPIP_CORE();
    unsigned i = 0;
    while (i < 4 && waiters[i].ticket) ++i;
    if (i == 4 || !resolver_count || epoch != atomic_load(&installed)) {
        UNLOCK_TCPIP_CORE();
        return -2;
    }
    unsigned server = primary, origin = resolvers[server].origin;
    d2_waiter *slot = &waiters[i];
    next_ticket += 4U;
    if (!next_ticket) next_ticket = 4U;
    unsigned ticket = next_ticket | i;
    *slot = (d2_waiter){.ticket=ticket};
    err_t err = dns_gethostbyname(host, &ip, dns_complete204, (void *)(uintptr_t)ticket);
    int rc = err;
    if (err == ERR_INPROGRESS) {
        while (!slot->done && epoch == atomic_load(&installed) &&
               rtos_get_time() - start < timeout_ms) {
            UNLOCK_TCPIP_CORE();
            os_time_dly(1);
            LOCK_TCPIP_CORE();
        }
        rc = !slot->done ? -100 : slot->done < 0 ? -101 : 0;
        ip = slot->ip;
    }
    slot->ticket = 0;
    if (epoch != atomic_load(&installed) || epoch != xiaotai_net_dhcp_generation())
        rc = -102;
    unsigned next = 0;
    if ((rc == -100 || rc == -101) && server == primary && resolver_count > 1) {
        primary = (primary+1U) % resolver_count;
        publish_servers();
        next = resolvers[primary].origin;
    }
    UNLOCK_TCPIP_CORE();
    unsigned elapsed = rtos_get_time() - start;
    if (stage <= 2 || rc || elapsed >= 500U) {
        X202("net_dns", stage * 10U + origin, rc);
        X202("net_dns_ms", stage, elapsed);
        if (next) X202("net_rotate", origin, next);
    }
    if (rc) return rc;
resolved:
    if (!ip.addr) return -103;
    *result = (struct sockaddr_in){
        .sin_len=sizeof(*result), .sin_family=AF_INET, .sin_port=lwip_htons(port)
    };
    result->sin_addr.s_addr = ip.addr;
    return 0;
}
