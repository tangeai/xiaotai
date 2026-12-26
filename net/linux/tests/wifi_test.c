// SPDX-License-Identifier: MIT
/* No radios, system supplicant, DHCP client or real profiles. Exercise the
 * station's actual worker, sockets, scanner and shutdown with a private peer. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "managed_wifi.h"
#include "../station_gate.h"
#include "../station_psk.h"
#include <stdatomic.h>
#include "xiaotai/net.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static atomic_int changes;
static bool maintenance;

xiaotai_err_t xt_station_change_begin(void)
{
    if (maintenance) return XIAOTAI_ERR_INVALID_STATE;
    ++changes;
    return XIAOTAI_OK;
}

void xt_station_change_end(void) { assert(atomic_fetch_sub(&changes, 1) > 0); }

typedef struct {
    struct sockaddr_un address;
    socklen_t size;
} Peer;

static void reply(int fd, const Peer *peer, const char *data)
{
    size_t len = strlen(data);
    assert(sendto(fd, data, len, 0, (const struct sockaddr *)&peer->address, peer->size) == (ssize_t)len);
}

/* The worker may be updating a snapshot when a read starts. */
#define EXPECT_STATION(call, expected) do {                     \
    xiaotai_err_t status_;                                      \
    unsigned left_ = 100;                                       \
    while ((status_ = (call)) == XIAOTAI_ERR_BUSY && --left_)   \
        usleep(1000);                                           \
    if (status_ != (expected)) fprintf(stderr, "station %d expected %d at %d\n", status_, (expected), __LINE__); \
    assert(status_ == (expected));                              \
} while (0)

static uint64_t exercise_profiles(void)
{
    xiaotai_net_profiles_t s;
    EXPECT_STATION(xiaotai_net_profiles(&s), XIAOTAI_OK);
    assert(s.revision && s.count == 6 && !s.scanning);
    assert(!s.connect_sequence && !s.rejected_sequence && !s.candidate[0] && !s.automatic);
    assert(s.candidate_security == XIAOTAI_NET_SECURITY_OTHER && s.scan_sequence == 1 && !s.scan_error);
    assert(xiaotai_net_profiles(NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_net_network_t ap = {0};
    bool rejected = true;
    EXPECT_STATION(xiaotai_net_profile_row(s.revision, 0, &ap, &rejected), XIAOTAI_OK);
    assert(ap.available && !ap.saved && ap.supported && ap.secure && !rejected);
    assert(!strcmp(ap.ssid, "Lab A") && ap.signal_valid && ap.signal_dbm == -30);
    assert(ap.security == XIAOTAI_NET_SECURITY_WPA2);
    EXPECT_STATION(xiaotai_net_profile_row(s.revision, 1, &ap, &rejected), XIAOTAI_OK);
    assert(!ap.saved && ap.supported && !ap.secure && !rejected);
    assert(!strcmp(ap.ssid, "Lab A") && ap.security == XIAOTAI_NET_SECURITY_OPEN);
    EXPECT_STATION(xiaotai_net_profile_row(s.revision, 2, &ap, &rejected), XIAOTAI_OK);
    assert(!ap.supported && ap.secure && !strcmp(ap.ssid, "Other"));
    assert(ap.security == XIAOTAI_NET_SECURITY_WPA3);
    EXPECT_STATION(xiaotai_net_profile_row(s.revision, 3, &ap, &rejected), XIAOTAI_OK);
    assert(!ap.supported && ap.secure && !strcmp(ap.ssid, "Other") && ap.security == XIAOTAI_NET_SECURITY_WEP);
    EXPECT_STATION(xiaotai_net_profile_row(s.revision, 4, &ap, &rejected), XIAOTAI_OK);
    assert(!ap.supported && ap.secure && !strcmp(ap.ssid, "Other") && ap.security == XIAOTAI_NET_SECURITY_ENTERPRISE);
    EXPECT_STATION(xiaotai_net_profile_row(s.revision, 5, &ap, &rejected), XIAOTAI_OK);
    assert(!ap.supported && ap.secure && !strcmp(ap.ssid, "Other") && ap.security == XIAOTAI_NET_SECURITY_OTHER);
    rejected = true;
    EXPECT_STATION(xiaotai_net_profile_row(s.revision, 6, &ap, &rejected), XIAOTAI_ERR_NOT_FOUND);
    EXPECT_STATION(xiaotai_net_profile_row(s.revision + 1, 0, &ap, &rejected), XIAOTAI_ERR_INVALID_STATE);
    assert(!ap.supported && !strcmp(ap.ssid, "Other") && rejected);
    xiaotai_net_profile_request_t q = {.op = XIAOTAI_NET_PROFILE_REUSE,
        .revision = s.revision, .security = XIAOTAI_NET_SECURITY_WPA2, .credentials.ssid = "Lab A"};
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_NOT_FOUND);
    q.op = XIAOTAI_NET_PROFILE_FORGET;
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_NOT_FOUND);
    q.op = XIAOTAI_NET_PROFILE_CONNECT;
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_INVALID_ARG);
    strcpy(q.credentials.password, "sample-test");
    q.security = XIAOTAI_NET_SECURITY_OPEN;
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_INVALID_ARG);
    q.security = XIAOTAI_NET_SECURITY_WPA3;
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_NOT_SUPPORTED);
    q.security = XIAOTAI_NET_SECURITY_WPA;
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_NOT_FOUND);
    /* No WPA row exists. A valid byte string must reach the exact-pair check. */
    strcpy(q.credentials.password, "sample-中文");
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_NOT_FOUND);
    q.credentials.password[6] = 127;
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_INVALID_ARG);
    q.credentials.password[6] = '\t';
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_INVALID_ARG);
    memset(q.credentials.password, 'A', 64);
    q.credentials.password[64] = 0;
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_NOT_FOUND);
    q.credentials.password[60] = 'z';
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_INVALID_ARG);
    memset(q.credentials.password, 'a', sizeof q.credentials.password);
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_INVALID_ARG);
    strcpy(q.credentials.password, "sample-test");
    q.security = XIAOTAI_NET_SECURITY_WPA2;
    q.revision++;
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_INVALID_STATE);
    q.revision = 0;
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_ERR_INVALID_ARG);
    q.hidden = true;
    EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_OK);
    memset(&q, 0, sizeof(q));
    return s.revision;
}

static void exercise(int fd)
{
    static const char results[] =
        "bssid / frequency / signal level / flags / ssid\n"
        "02:00:00:00:00:01\t2412\t-66\t[WPA2-PSK-CCMP][ESS]\tLab\\x20A\n"
        "02:00:00:00:00:02\t2412\t-30\t[WPA2-PSK-CCMP][ESS]\tLab A\n"
        "02:00:00:00:00:03\t2412\t-40\t[ESS]\tLab A\n"
        "02:00:00:00:00:04\t2412\t-42\t[SAE][ESS]\tOther\n"
        "02:00:00:00:00:08\t2412\t-44\t[WEP][ESS]\tOther\n"
        "02:00:00:00:00:09\t2412\t-46\t[WPA2-EAP-CCMP][ESS]\tOther\n"
        "02:00:00:00:00:10\t2412\t-48\t[OWE][ESS]\tOther\n"
        "02:00:00:00:00:05\t2412\t-45\t[ESS]\tbad\\x00name\n"
        "02:00:00:00:00:06\t2412\t\t[ESS]\tinvalid\n"
        "02:00:00:00:00:07\t2412\t-25\t[ESS]\t\n";
    Peer events = {0};
    int scanned = 0, polled = 0;
    for (unsigned i = 0; i < 200; ++i) {
        XtNetworkSnapshot s;
        assert(xt_wifi_snapshot(&s) == 0);
        if (s.ap_count && polled) {
            assert(scanned && !s.scanning && !s.has_ip && s.ap_count == 6);
            assert(!strcmp(s.aps[0].ssid, "Lab A") && s.aps[0].signal_dbm == -30);
            assert(!strcmp(s.aps[0].bssid, "02:00:00:00:00:02"));
            assert(s.aps[0].security == XT_WIFI_WPA2_PSK);
            assert(!strcmp(s.aps[1].ssid, "Lab A") && s.aps[1].security == XT_WIFI_OPEN);
            assert(s.aps[2].security == XT_WIFI_SAE && s.aps[5].security == XT_WIFI_UNSUPPORTED);
            return;
        }
        struct pollfd p = {fd, POLLIN, 0};
        int ready = poll(&p, 1, 25);
        if (!ready || (ready < 0 && errno == EINTR)) continue;
        assert(ready > 0 && (p.revents & POLLIN));
        Peer sender;
        sender.size = sizeof(sender.address);
        char text[512];
        ssize_t n = recvfrom(fd, text, sizeof(text)-1, 0,
                             (struct sockaddr *)&sender.address, &sender.size);
        assert(n > 0);
        text[n] = 0;
        if (!strcmp(text, "ATTACH")) {
            events = sender;
            reply(fd, &sender, "OK\n");
            xiaotai_net_profile_request_t scan = {.op = XIAOTAI_NET_PROFILE_SCAN};
            maintenance = true;
            EXPECT_STATION(xiaotai_net_profile_submit(&scan), XIAOTAI_ERR_INVALID_STATE);
            maintenance = false;
            EXPECT_STATION(xiaotai_net_profile_submit(&scan), XIAOTAI_OK);
            assert(xiaotai_net_profile_submit(&scan) == XIAOTAI_ERR_BUSY);
        } else if (!strcmp(text, "STATUS")) {
            if (scanned && s.ap_count) polled = 1;
            reply(fd, &sender, "wpa_state=DISCONNECTED\n");
        } else if (!strcmp(text, "SCAN")) {
            assert(events.size);
            reply(fd, &sender, "OK\n");
            reply(fd, &events, "<3>CTRL-EVENT-SCAN-RESULTS\n");
        } else if (!strcmp(text, "SCAN_RESULTS")) {
            reply(fd, &sender, results);
            scanned = 1;
        } else {
            reply(fd, &sender, "FAIL\n");
        }
    }
    assert(0 && "scan did not finish");
}

/* A rejected command before association must still end the admitted join.
 * A later failed scan must not replace that result or change the old rows. */
static void exercise_failures(int fd)
{
    xiaotai_net_profiles_t s;
    bool scan = false;
    for (int i = 0; i < 200; ++i) {
        EXPECT_STATION(xiaotai_net_profiles(&s), XIAOTAI_OK);
        if (s.connect_sequence) {
            assert(s.connect_sequence == 1 && s.connect_error && !s.rejected_sequence);
            assert(!s.connecting && !s.candidate[0] && s.candidate_security == XIAOTAI_NET_SECURITY_OTHER);
            if (!scan) {
                const xiaotai_net_profile_request_t q = {.op = XIAOTAI_NET_PROFILE_SCAN};
                EXPECT_STATION(xiaotai_net_profile_submit(&q), XIAOTAI_OK);
                scan = true;
            } else if (s.scan_sequence == 2) {
                assert(s.scan_error && !s.scanning && s.count == 6);
                return;
            }
        }
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, 25) <= 0) continue;
        Peer peer;
        peer.size = sizeof peer.address;
        char message[512];
        ssize_t n = recvfrom(fd, message, sizeof message - 1, 0, (struct sockaddr *)&peer.address, &peer.size);
        assert(n > 0);
        message[n] = 0;
        reply(fd, &peer, !strcmp(message, "STATUS") ? "wpa_state=DISCONNECTED\n" : "FAIL\n");
    }
    assert(0 && "missing asynchronous station result");
}

static void derive_profile_key(void)
{
    /* RFC 6070, iteration count 4096, followed by the WPA "IEEE" fixture.
     * The latter checks the second PBKDF2 block as well as the first. */
    static const uint8_t prefix[] = {
        0x4b, 0x00, 0x79, 0x01, 0xb7, 0x65, 0x48, 0x9a, 0xbe, 0xad,
        0x49, 0xd9, 0x26, 0xf7, 0x21, 0xd0, 0x65, 0xa4, 0x29, 0xc1
    };
    static const uint8_t ieee[] = {
        0xf4,0x2c,0x6f,0xc5,0x2d,0xf0,0xeb,0xef,0x9e,0xbb,0x4b,0x90,0xb3,0x8a,0x5f,0x90,
        0x2e,0x83,0xfe,0x1b,0x13,0x5a,0x70,0xe2,0x3a,0xed,0x76,0x2e,0x97,0x10,0xa1,0x2e
    };
    uint8_t derived[32];
    assert(!station_psk("password","salt",derived) && !memcmp(prefix,derived,sizeof prefix));
    assert(!station_psk("password","IEEE",derived) && !memcmp(ieee,derived,sizeof ieee));
    assert(station_psk("too-short","",derived));
    assert(station_psk("short","IEEE",derived));
    assert(station_psk("password","012345678901234567890123456789012",derived));
}

int main(void)
{
    derive_profile_key();
    char root[] = "/tmp/xt-wifi-XXXXXX";
    assert(mkdtemp(root));
    XtWifiOptions opt = {.interface="xt-test0", .state_dir=root, .run_dir=root, .control_dir=root};
    assert(xt_wifi_start(NULL) == -EINVAL);
    assert(xt_wifi_snapshot(NULL) == -EINVAL);
    assert(xt_wifi_request_scan() == -ESHUTDOWN);
    assert(xt_wifi_request_connect(NULL) == -EINVAL);
    assert(xt_wifi_request_connect(&(XtWifiConnectRequest){.ssid="test", .security=XT_WIFI_WPA2_PSK}) == -EINVAL);
    opt.interface = "..";
    assert(xt_wifi_start(&opt) == -EINVAL);
    opt.interface = "xt-test0";
    opt.timeout_ms = 5;
    assert(xt_wifi_start(&opt) == -EINVAL);
    opt.timeout_ms = 0;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    int n = snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/%s", root, opt.interface);
    assert(n > 0 && (size_t)n < sizeof(addr.sun_path));
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    assert(fd >= 0 && !bind(fd, (struct sockaddr *)&addr, sizeof(addr)));
    assert(xt_wifi_start(&opt) == 0);
    assert(xt_wifi_start(&opt) == -EALREADY);
    exercise(fd);
    uint64_t revision = exercise_profiles();
    exercise_failures(fd);
    xt_wifi_stop();
    assert(!atomic_load(&changes));
    xiaotai_net_profiles_t view = {.revision = revision};
    EXPECT_STATION(xiaotai_net_profiles(&view), XIAOTAI_ERR_INVALID_STATE);
    assert(view.revision == revision);
    xt_wifi_stop();
    XtNetworkSnapshot s;
    assert(!xt_wifi_snapshot(&s) && s.state == XT_NETWORK_STOPPED && !s.has_ip);
    assert(xt_wifi_request_disconnect() == -ESHUTDOWN);
    assert(close(fd) == 0 && unlink(addr.sun_path) == 0);

    /* An open-network legacy record. The service is absent during restart. */
    char path[128];
    n = snprintf(path, sizeof(path), "%s/wifi.profile", root);
    assert(n > 0 && (size_t)n < sizeof(path));
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    const char sample[] = "LUCKFOX-WIFI-1\n4c6162\n0\n0\n\n";
    assert(fd >= 0 && write(fd, sample, sizeof(sample)-1) == (ssize_t)sizeof(sample)-1);
    assert(!close(fd) && !xt_wifi_start(&opt));
    xiaotai_net_network_t ap;
    bool rejected;
    EXPECT_STATION(xiaotai_net_profile_row(revision, 0, &ap, &rejected), XIAOTAI_ERR_INVALID_STATE);
    EXPECT_STATION(xiaotai_net_profiles(&view), XIAOTAI_OK);
    assert(view.revision > revision);
    for (int i = 0; i < 300 && !xt_wifi_is_saved("Lab", XT_WIFI_OPEN); ++i) usleep(5000);
    assert(xt_wifi_is_saved("Lab", XT_WIFI_OPEN));
    assert(!xt_wifi_is_saved("Lab", XT_WIFI_WPA2_PSK));
    xt_wifi_stop();
    assert(!unlink(path) && !xt_wifi_start(&opt));
    assert(!xt_wifi_is_saved("Lab", XT_WIFI_OPEN));
    xt_wifi_stop();
    assert(!rmdir(root));
    puts("managed Wi-Fi: station scan, AP identity, saved profiles, stop and restart passed");
}
