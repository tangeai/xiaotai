// SPDX-License-Identifier: MIT
/* A private supplicant socket and a test-only lease peer exercise the
 * production worker, including stop/rollback, without touching a radio.
 * The test binary itself handles the lease hook in a child process. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "managed_wifi.h"
#include "../station_gate.h"
#include <string.h>
#include "xiaotai/net.h"
#include <arpa/inet.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char root[] = "/tmp/xt-station-XXXXXX";
static char nic[16];
static atomic_int admitted, finished;
static atomic_bool stopping;
static int fd;
static struct sockaddr_un events;
static socklen_t events_size;

static void path_for(char *path, size_t cap, const char *name)
{
    int n = snprintf(path, cap, "%s/%s", root, name);
    assert(n > 0 && (size_t)n < cap);
}

static int open_local(const char *name, int flags)
{
    char path[168];
    path_for(path, sizeof path, name);
    return open(path, flags | O_NOFOLLOW | O_CLOEXEC, 0600);
}

static void write_file(const char *name, const char *content, int flags)
{
    int f = open_local(name, O_CREAT | O_WRONLY | flags);
    assert(f >= 0 && write(f, content, strlen(content)) == (ssize_t)strlen(content));
    assert(!close(f));
}

static void read_file(const char *name, char *data, size_t cap)
{
    int f = open_local(name, O_RDONLY);
    assert(f >= 0);
    ssize_t n = read(f, data, cap - 1);
    assert(n > 0 && (size_t)n < cap - 1 && !close(f));
    data[n] = '\0';
}

/* Linked only into this fixture. No address is configured on the host. */
int __wrap_getifaddrs(struct ifaddrs **out);
void __wrap_freeifaddrs(struct ifaddrs *item);
static struct ifaddrs fixture;
int __wrap_getifaddrs(struct ifaddrs **out)
{
    static struct sockaddr_in address;
    address.sin_family = AF_INET;
    assert(inet_pton(AF_INET, "192.0.2.15", &address.sin_addr) == 1);
    fixture.ifa_name = nic;
    fixture.ifa_flags = IFF_UP;
    fixture.ifa_addr = (struct sockaddr *)&address;
    *out = &fixture;
    return 0;
}
void __wrap_freeifaddrs(struct ifaddrs *item)
{
    assert(item == &fixture);
}

/* APP_UDHCPC_PATH points to this executable only in this host test. */
static int lease_peer(int argc, char **argv)
{
    if (argc != 6 || strcmp(argv[0], "udhcpc") || strcmp(argv[1], "-i") || strncmp(argv[2], "xtr", 3) ||
        strcmp(argv[3], "-p") || strncmp(argv[4], "/tmp/xt-station-", 16) || strcmp(argv[5], "-f"))
        return 2;
    char *end = strrchr(argv[4], '/');
    if (!end || (size_t)(end - argv[4]) != sizeof root - 1) return 2;
    memcpy(root, argv[4], sizeof root - 1);
    char request[80], ack[80], text[256], pid[48];
    snprintf(request, sizeof request, "dhcp-%s.request", argv[2]);
    snprintf(ack, sizeof ack, "dhcp-%s.ack", argv[2]);
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGUSR1);
    sigaddset(&signals, SIGUSR2);
    sigaddset(&signals, SIGTERM);
    assert(!sigprocmask(SIG_BLOCK, &signals, NULL));
    alarm(55);
    snprintf(pid, sizeof pid, "%ld\n", (long)getpid());
    write_file(end + 1, pid, O_EXCL);
    for (;;) {
        int sig;
        assert(!sigwait(&signals, &sig));
        if (sig == SIGTERM) return 0;
        if (sig != SIGUSR1) continue;
        int f = open_local(request, O_RDONLY);
        if (f < 0) continue;
        ssize_t n = read(f, text, sizeof text - 1);
        close(f);
        if (n <= 0) continue;
        text[n] = 0;
        char nonce[40], born[32];
        long owner;
        if (sscanf(text, "%39s %*s %ld %31s", nonce, &owner, born) != 3 || owner != getpid()) continue;
        snprintf(text, sizeof text, "%s 192.0.2.15 %ld %s\n", nonce, owner, born);
        write_file(ack, text, O_TRUNC);
    }
}

xiaotai_err_t xt_station_change_begin(void)
{
    if (atomic_exchange(&admitted, 1)) return XIAOTAI_ERR_BUSY;
    return XIAOTAI_OK;
}

void xt_station_change_end(void)
{
    /* The worker must have finished publishing the final revision before
     * releasing the maintenance gate, even on failure. */
    XtNetworkSnapshot state;
    assert(!xt_wifi_snapshot(&state) && !state.connecting && !state.connecting_ssid[0]);
    ++finished;
    assert(atomic_exchange(&admitted, 0) == 1);
}

static const char *const names[] = {"Guest", "Lab", "IEEE"};
static const char *const suites[] = {"NONE", "WPA-PSK", "WPA2-PSK"};
static const char *const ids[] = {"4775657374", "4c6162", "49454545"};
static const char *const psk_ieee = "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e";
static int mode, active_id, active_kind, candidate, bound, reattached;
static int removes, old_selects, restored[4], disconnected, selections, keys, disabled;
static bool bad_set, bad_remove, wrong, hold, fail_enable, drop_status;
static int next_id = 10;
static void send_msg(const struct sockaddr_un *peer, socklen_t size, const char *text)
{
    ssize_t sent = sendto(fd, text, strlen(text), 0, (const struct sockaddr *)peer, size);
    assert(sent == (ssize_t)strlen(text) || (sent < 0 && errno == ECONNREFUSED));
}
static void event(const char *s)
{
    assert(events_size);
    send_msg(&events, events_size, s);
}
static void wrong_key(int id)
{
    char s[150];
    snprintf(s, sizeof s, "<3>CTRL-EVENT-SSID-TEMP-DISABLED id=%d ssid=\"test\" reason=WRONG_KEY\n", id);
    event(s);
}

static void service(void)
{
    struct pollfd p = {fd, POLLIN, 0};
    int ready = poll(&p, 1, 12);
    if (!ready || (ready < 0 && errno == EINTR)) return;
    assert(ready == 1 && (p.revents & POLLIN));
    struct sockaddr_un peer;
    socklen_t len = sizeof peer;
    char message[512], answer[450];
    ssize_t bytes = recvfrom(fd, message, sizeof message - 1, 0, (struct sockaddr *)&peer, &len);
    assert(bytes > 0);
    message[bytes] = 0;
    const char *reply = "OK\n";
    int id = -1;
    char ssid[66], field[100];
    bool scanned = false, rejected = false;
    if (!strcmp(message, "ATTACH")) {
        events = peer;
        events_size = len;
        ++reattached;
    } else if (!strcmp(message, "STATUS")) {
        if (drop_status) {
            drop_status = false;
            return;
        }
        if (active_id) {
            snprintf(answer, sizeof answer, "wpa_state=COMPLETED\nid=%d\nssid=%s\nkey_mgmt=%s\n", active_id,
                     names[active_kind], suites[active_kind]);
            reply = answer;
        } else
            reply = "wpa_state=DISCONNECTED\n";
    } else if (!strcmp(message, "LIST_NETWORKS")) {
        reply = "network id / ssid / bssid / flags\n1\tother\tany\t\n2\tkept\tany\t\n3\toff\tany\t[DISABLED]\n";
    } else if (!strcmp(message, "ADD_NETWORK")) {
        candidate = next_id++;
        snprintf(answer, sizeof answer, "%d\n", candidate);
        reply = answer;
    } else if (sscanf(message, "SET_NETWORK %d ssid %65s", &id, ssid) == 2) {
        mode = 0;
        while (mode < 3 && strcmp(ids[mode], ssid)) ++mode;
        assert(mode < 3);
        if (bad_set) reply = "FAIL\n";
    } else if (sscanf(message, "SET_NETWORK %d psk %99s", &id, field) == 2) {
        assert(strlen(field) == 64);
        if (mode == 2) assert(!strcmp(field, psk_ieee));
        ++keys;
    } else if (sscanf(message, "SET_NETWORK %d proto %99s", &id, field) == 2) {
        assert(!strcmp(field, mode == 2 ? "RSN" : "WPA"));
    } else if (!strncmp(message, "GET_NETWORK ", 12)) {
        reply = "FAIL\n";
    } else if (sscanf(message, "SELECT_NETWORK %d", &id) == 1) {
        if (id == candidate) {
            ++selections;
            if (wrong) rejected = true;
            if (wrong || hold)
                active_id = 0;
            else {
                active_id = id;
                active_kind = mode;
            }
        } else {
            ++old_selects;
            active_id = id;
            active_kind = bound;
        }
    } else if (sscanf(message, "ENABLE_NETWORK %d", &id) == 1) {
        assert(id == 1 || id == 2);
        ++restored[id];
        if (fail_enable && id == 1) reply = "FAIL\n";
    } else if (sscanf(message, "DISABLE_NETWORK %d", &id) == 1) {
        assert(id == candidate);
        ++disabled;
    } else if (sscanf(message, "REMOVE_NETWORK %d", &id) == 1) {
        ++removes;
        assert(id == candidate);
        if (bad_remove)
            reply = "FAIL\n";
        else if (active_id == id)
            active_id = 0;
    } else if (!strcmp(message, "DISCONNECT")) {
        ++disconnected;
        active_id = 0;
    } else if (!strcmp(message, "SCAN"))
        scanned = true;
    else if (!strcmp(message, "SCAN_RESULTS")) {
        reply = "bssid / frequency / signal level / flags / ssid\n"
                "02:00:00:00:00:01\t2412\t-26\t[ESS]\tGuest\n"
                "02:00:00:00:00:02\t2412\t-44\t[WPA-PSK-TKIP][ESS]\tLab\n"
                "02:00:00:00:00:03\t2412\t-50\t[WPA2-PSK-CCMP][ESS]\tIEEE\n";
    } else if (strncmp(message, "SET_NETWORK ", 12))
        reply = "FAIL\n";
    send_msg(&peer, len, reply);
    if (scanned) event("<3>CTRL-EVENT-SCAN-RESULTS\n");
    if (rejected) wrong_key(candidate);
}

static int64_t now_ms(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC, &t));
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

#define WAIT_UNTIL(condition)                                                                                       \
    do {                                                                                                            \
        int64_t deadline_ = now_ms() + 8500;                                                                        \
        while (!(condition)) {                                                                                      \
            if (now_ms() > deadline_) {                                                                             \
                fprintf(stderr, "station fixture timeout line %d: %s\n", __LINE__, #condition);                     \
                abort();                                                                                            \
            }                                                                                                       \
            service();                                                                                              \
        }                                                                                                           \
    } while (0)

static xiaotai_net_profiles_t snapshot(void)
{
    xiaotai_net_profiles_t p;
    for (unsigned i = 0; i < 1000; ++i) {
        int rc = xiaotai_net_profiles(&p);
        if (!rc) return p;
        assert(rc == XIAOTAI_ERR_BUSY);
        usleep(1000);
    }
    abort();
}

static void submit(int op, int kind, bool allow)
{
    xiaotai_net_profile_request_t q = {.op = op, .allow_current = allow};
    if (op != XIAOTAI_NET_PROFILE_SCAN) {
        q.security = kind == 0   ? XIAOTAI_NET_SECURITY_OPEN
                     : kind == 1 ? XIAOTAI_NET_SECURITY_WPA
                                 : XIAOTAI_NET_SECURITY_WPA2;
        strcpy(q.credentials.ssid, names[kind]);
        if (op == XIAOTAI_NET_PROFILE_CONNECT && kind) strcpy(q.credentials.password, "password");
    }
    for (unsigned i = 0; i < 100; ++i) {
        if (op != XIAOTAI_NET_PROFILE_SCAN) q.revision = snapshot().revision;
        int rc = xiaotai_net_profile_submit(&q);
        if (rc == XIAOTAI_OK) return;
        if (rc != XIAOTAI_ERR_BUSY && rc != XIAOTAI_ERR_INVALID_STATE) {
            fprintf(stderr, "submit %d, kind %d failed: %d\n", op, kind, rc);
            abort();
        }
        service();
    }
    abort();
}

static void join_network(int op, int kind)
{
    uint64_t seq = snapshot().connect_sequence;
    /* Taking over an automatic attempt restores its pre-selection
     * networks once. The new connection restores its own set again. */
    int restores = snapshot().automatic ? 2 : 1;
    int enables = restored[2];
    submit(op, kind, false);
    WAIT_UNTIL(!atomic_load(&admitted));
    xiaotai_net_profiles_t outcome = snapshot();
    XtNetworkSnapshot state;
    assert(!xt_wifi_snapshot(&state));
    if (outcome.connect_error)
        fprintf(stderr, "join result %d, %s: %s\n", outcome.connect_error, state.status, state.error);
    assert(outcome.connect_sequence == seq + 1 && !outcome.connect_error && !outcome.connecting);
    assert(state.saved && state.has_ip && !strcmp(state.current_ssid, names[kind]));
    assert(xt_wifi_is_saved(names[kind], (XtWifiSecurity)kind));
    assert(restored[2] == enables + restores && !restored[3]);
    bound = kind;
}

static void start(void)
{
    int last = reattached;
    XtWifiOptions opt = {
        .interface = nic, .state_dir = root, .run_dir = root, .control_dir = root, .timeout_ms = 1600};
    assert(!xt_wifi_start(&opt));
    WAIT_UNTIL(reattached > last);
}

static void *stop_worker(void *data)
{
    (void)data;
    xt_wifi_stop();
    atomic_store(&stopping, true);
    return NULL;
}
static void stop(void)
{
    pthread_t task;
    atomic_store(&stopping, false);
    assert(!pthread_create(&task, NULL, stop_worker, NULL));
    WAIT_UNTIL(atomic_load(&stopping));
    assert(!pthread_join(task, NULL));
    assert(!atomic_load(&admitted));
    active_id = 0;
}

static void auth_and_rollback(void)
{
    start();
    submit(XIAOTAI_NET_PROFILE_SCAN, 0, false);
    WAIT_UNTIL(!atomic_load(&admitted));
    assert(snapshot().count == 3);
    int n = restored[2];
    bad_set = bad_remove = fail_enable = true;
    submit(XIAOTAI_NET_PROFILE_CONNECT, 2, false);
    WAIT_UNTIL(removes >= 1);
    assert(atomic_load(&admitted) && snapshot().connecting && !snapshot().connect_sequence);
    const XtWifiConnectRequest another = {.ssid = "Guest", .security = XT_WIFI_OPEN};
    assert(xt_wifi_request_connect(&another) == -EBUSY);
    WAIT_UNTIL(!atomic_load(&admitted));
    assert(snapshot().connect_error && !snapshot().connecting && restored[2] > n && disabled);
    bad_set = bad_remove = fail_enable = false;
    join_network(XIAOTAI_NET_PROFILE_CONNECT, 0);
    join_network(XIAOTAI_NET_PROFILE_CONNECT, 1);
    join_network(XIAOTAI_NET_PROFILE_CONNECT, 2);
    assert(keys == 2);
    char history[2048];
    read_file("wifi.history", history, sizeof history);
    assert(strstr(history, ids[0]) && strstr(history, ids[1]) && strstr(history, psk_ieee));
    assert(!strstr(history, "password"));

    /* A failed command enters asynchronous repair. The selection reply
     * alone must not release the gate before the previous lease is back. */
    int old = old_selects;
    uint64_t seq = snapshot().connect_sequence;
    bad_set = true;
    submit(XIAOTAI_NET_PROFILE_CONNECT, 0, false);
    WAIT_UNTIL(old_selects > old);
    assert(atomic_load(&admitted) && snapshot().connect_sequence == seq);
    WAIT_UNTIL(!atomic_load(&admitted));
    assert(snapshot().connect_sequence == seq + 1 && snapshot().connect_error);
    bad_set = false;

    wrong = true;
    submit(XIAOTAI_NET_PROFILE_CONNECT, 1, false);
    WAIT_UNTIL(!atomic_load(&admitted));
    assert(snapshot().connect_error == XIAOTAI_ERR_NOT_ALLOWED && snapshot().rejected_sequence == 1);
    assert(xt_wifi_request_saved("Lab", XT_WIFI_WPA_PSK) == -EKEYREJECTED);
    wrong = false;
    int previous = candidate;
    wrong_key(previous);
    join_network(XIAOTAI_NET_PROFILE_REUSE, 0);
    assert(snapshot().rejected_sequence == 1);

    hold = true;
    submit(XIAOTAI_NET_PROFILE_CONNECT, 2, false);
    WAIT_UNTIL(!atomic_load(&admitted));
    assert(snapshot().connect_error == XIAOTAI_ERR_TIMEOUT);
    hold = false;
    int rejoined = reattached;
    drop_status = true;
    event("<3>CTRL-EVENT-CONNECTED\n");
    WAIT_UNTIL(reattached > rejoined);
    stop();
}

static void cancellation_and_forget(void)
{
    int before = selections;
    write_file("wifi.history", "bad-row\n", O_APPEND);
    hold = true;
    start();
    WAIT_UNTIL(selections > before);
    assert(snapshot().automatic && snapshot().count == 3);
    assert(xt_wifi_is_saved("Guest", XT_WIFI_OPEN));
    assert(xt_wifi_is_saved("IEEE", XT_WIFI_WPA2_PSK));
    hold = false;
    join_network(XIAOTAI_NET_PROFILE_CONNECT, 2);

    int current = disconnected, selects = old_selects, second = restored[2];
    hold = true;
    before = selections;
    submit(XIAOTAI_NET_PROFILE_CONNECT, 1, false);
    WAIT_UNTIL(selections > before);
    assert(!xt_wifi_request_disconnect());
    WAIT_UNTIL(!atomic_load(&admitted));
    assert(disconnected == current + 1 && old_selects == selects && restored[2] > second);
    assert(snapshot().connect_error == XIAOTAI_ERR_INVALID_STATE && !snapshot().connecting);
    hold = false;
    join_network(XIAOTAI_NET_PROFILE_REUSE, 2);
    current = disconnected;
    submit(XIAOTAI_NET_PROFILE_FORGET, 0, false);
    WAIT_UNTIL(!atomic_load(&admitted));
    assert(!snapshot().forget_error && !xt_wifi_is_saved("Guest", XT_WIFI_OPEN) && disconnected == current);
    submit(XIAOTAI_NET_PROFILE_FORGET, 2, true);
    WAIT_UNTIL(!atomic_load(&admitted));
    assert(!snapshot().forget_error && !xt_wifi_is_saved("IEEE", XT_WIFI_WPA2_PSK) && disconnected == current + 1);
    join_network(XIAOTAI_NET_PROFILE_CONNECT, 0);
    assert(xt_wifi_is_saved("Guest", XT_WIFI_OPEN));
    before = selections;
    hold = true;
    submit(XIAOTAI_NET_PROFILE_CONNECT, 1, false);
    WAIT_UNTIL(selections > before);
    second = restored[2];
    selects = old_selects;
    fail_enable = true;
    stop();
    assert(old_selects == selects + 1 && restored[2] == second + 1 && !restored[3]);
}

static void close_peer(void)
{
    char file[64], text[64];
    snprintf(file, sizeof file, "udhcpc-%s.pid", nic);
    read_file(file, text, sizeof text);
    pid_t child = (pid_t)strtol(text, NULL, 10);
    assert(child > 1 && waitpid(child, NULL, WNOHANG) == 0);
    assert(kill(child, SIGTERM) == 0);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    close(fd);
    DIR *dir = opendir(root);
    assert(dir);
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        assert(!unlinkat(dirfd(dir), entry->d_name, 0));
    }
    assert(!closedir(dir) && !rmdir(root));
}

int main(int argc, char **argv)
{
    if (argc > 1) return lease_peer(argc, argv);
    assert(mkdtemp(root));
    snprintf(nic, sizeof nic, "xtr%ld", (long)getpid());
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    path_for(addr.sun_path, sizeof addr.sun_path, nic);
    fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    assert(fd >= 0 && !bind(fd, (struct sockaddr *)&addr, sizeof addr));
    auth_and_rollback();
    cancellation_and_forget();
    close_peer();
    printf("station replay passed, %d completions\n", atomic_load(&finished));
    return 0;
}
