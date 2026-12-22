/* Included by the platform client. No allocator hooks or hot-path output.
 * The per-stage receive timeout does not bound getaddrinfo(). */
#if XIAOTAI_TX_DIAG >= 2
static uint32_t xclk_begin(unsigned attempt, const char *stage)
{
    uint32_t start = rtos_get_time();
    BK_LOGI(TAG, "[XCLK] a=%u stage=%s-begin t=%u\n", attempt, stage, start);
    return start;
}
static void xclk_end(unsigned attempt, const char *stage, int rc, int error,
                     uint32_t start)
{
    BK_LOGI(TAG, "[XCLK] a=%u stage=%s rc=%d err=%d dt=%u\n",
            attempt, stage, rc, error, (uint32_t)(rtos_get_time() - start));
}
#define XCLK_BEGIN(a, stage) xclk_begin((a), (stage))
#define XCLK_END(a, stage, rc, error, start) xclk_end((a), (stage), (rc), (error), (start))
#else
#define XCLK_BEGIN(a, stage) 0U
#define XCLK_END(a, stage, rc, error, start) ((void)0)
#endif

static int synchronize_clock(void)
{
    /* Preserve the original server order, validation, retries and ownership. */
    if (s_clock_synchronized) return BK_OK;
    time_t previous = xiaotai_time_now();
    static const char *servers[] = {"pool.ntp.org", "ntp.aliyun.com"};
    for (size_t attempt = 0; attempt < sizeof(servers) / sizeof(servers[0]); ++attempt) {
#ifdef XIAOTAI_204D2
        unsigned a = (unsigned)attempt + 1U;
        struct sockaddr_in remote;
        int rc = xiaotai_net_resolve(servers[attempt], 123, &remote, a, 2400U);
        if (rc != 0) continue;
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0 || xiaotai_net_set_recv_timeout(fd, 2000U) ||
            xiaotai_net_set_send_timeout(fd, 1000U)) {
            X202("net_ntp_err", a, fd < 0 ? -2 : -1);
            if (fd >= 0) close(fd);
            continue;
        }
        uint32_t start = rtos_get_time();
        uint8_t packet[48] = {0x23};
        int sent = sendto(fd, packet, sizeof(packet), 0,
                          (const struct sockaddr *)&remote, sizeof(remote));
        int received = sent == (int)sizeof(packet) ?
            recv(fd, packet, sizeof(packet), 0) : -2;
        int error = received < 0 ? errno : 0;
        close(fd);
        X202("net_ntp", a, received);
        X202("net_ntp_ms", a, rtos_get_time() - start);
#else
        struct addrinfo hints = {0};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        struct addrinfo *address = NULL;
        unsigned a = (unsigned)attempt + 1U;
        uint32_t start = XCLK_BEGIN(a, "dns");
        int rc = getaddrinfo(servers[attempt], "123", &hints, &address);
        /* EAI result is authoritative for DNS; errno only for socket failures.
         * Capture errno before logging, time calls, close or freeaddrinfo. */
        XCLK_END(a, "dns", rc, 0, start);
        if (rc != 0 || address == NULL) {
            XCLK_END(a, "dns-address", address != NULL ? 1 : 0, 0, start);
            continue;
        }
        start = XCLK_BEGIN(a, "socket");
        int fd = socket(address->ai_family, address->ai_socktype,
                        address->ai_protocol);
        int error = fd < 0 ? errno : 0;
        XCLK_END(a, "socket", fd, error, start);
        if (fd < 0) {
            freeaddrinfo(address);
            continue;
        }
        start = XCLK_BEGIN(a, "timeout");
        rc = xiaotai_net_set_recv_timeout(fd, 2000U);
        error = rc != 0 ? errno : 0;
        XCLK_END(a, "timeout", rc, error, start);
        /* As before, failure to set the timeout is reported, not a new abort. */
        uint8_t packet[48] = {0};
        packet[0] = 0x23U;
        start = XCLK_BEGIN(a, "send");
        int sent = sendto(fd, packet, sizeof(packet), 0, address->ai_addr,
                          address->ai_addrlen);
        error = sent < 0 ? errno : 0;
        XCLK_END(a, "send", sent, error, start);
        int received = -1;
        if (sent == (int)sizeof(packet)) {
            start = XCLK_BEGIN(a, "recv");
            received = recv(fd, packet, sizeof(packet), 0);
            error = received < 0 ? errno : 0;
            XCLK_END(a, "recv", received, error, start);
        }
        close(fd);
        freeaddrinfo(address);
#endif
        if (received < (int)sizeof(packet)) continue;
        start = XCLK_BEGIN(a, "ntp-epoch");
        uint32_t ntp_seconds = ((uint32_t)packet[40] << 24) |
                               ((uint32_t)packet[41] << 16) |
                               ((uint32_t)packet[42] << 8) | packet[43];
        XCLK_END(a, "ntp-epoch", ntp_seconds > NTP_UNIX_EPOCH_DELTA ? 0 : -1, 0, start);
        if (ntp_seconds <= NTP_UNIX_EPOCH_DELTA) continue;
        start = XCLK_BEGIN(a, "unix-range");
        time_t now_seconds = (time_t)(ntp_seconds - NTP_UNIX_EPOCH_DELTA);
        XCLK_END(a, "unix-range", now_seconds >= 1700000000 ? 0 : -1, 0, start);
        if (now_seconds < 1700000000) continue;
        start = XCLK_BEGIN(a, "set");
        rc = xiaotai_time_set_unix(now_seconds);
        XCLK_END(a, "set", rc, 0, start);
        if (rc != 0) continue;
        start = XCLK_BEGIN(a, "verify");
        time_t verified = xiaotai_time_now();
        rc = verified >= now_seconds && verified <= now_seconds + 2 ? 0 : -1;
        XCLK_END(a, "verify", rc, 0, start);
        if (rc != 0) {
            BK_LOGE(TAG, "network clock verification failed unix=%lld\n",
                    (long long)verified);
            continue;
        }
        s_clock_synchronized = true;
        BK_LOGI(TAG,
                "network clock synchronized unix=%lu previous=%lu source=sntp_monotonic\n",
                (unsigned long)verified, (unsigned long)previous);
        (void)a; (void)start; (void)error;
        return BK_OK;
    }
    BK_LOGE(TAG, "network clock synchronization failed\n");
    return BK_FAIL;
}

#undef XCLK_BEGIN
#undef XCLK_END
