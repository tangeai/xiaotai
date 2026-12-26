// SPDX-License-Identifier: MIT
/* System-managed Wi-Fi station. One worker owns control sockets, profiles
 * and the DHCP handover. The existing network driver receives snapshots.
 * Retain legacy profile markers and id_str values across upgrades. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "managed_wifi.h"
#include "station_gate.h"
#include "xiaotai/net.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"
#include "station_psk.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <inttypes.h>
#include <limits.h>
#include <linux/netlink.h>
#include <linux/neighbour.h>
#include <linux/rtnetlink.h>
#include <linux/if.h>
#include <linux/sockios.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define REQUEST_COUNT 8
#define REPLY_SIZE 32768
#define SCAN_TIMEOUT_MS 15000
#define SAVED_SCAN_INTERVAL_MS 30000
#define SAVED_RETRY_MS 60000
#define COMMAND_TIMEOUT_MS 500
#define MAX_OLD_NETWORKS 64
#define DHCP_MAX_RECOVERIES 20
#define GATEWAY_OFFLINE_MS 45000
#define GATEWAY_PROBE_MS 5000
#define GATEWAY_RETRY_MS 60000
#define GATEWAY_MAX_ATTEMPTS 3u
#define RUNTIME_REPORTED 4u
#ifndef APP_DHCP_TIMEZONE
#define APP_DHCP_TIMEZONE "CST-8" /* Preserve the vendor lease hook environment. */
#endif
#ifndef APP_UDHCPC_PATH
#define APP_UDHCPC_PATH "/sbin/udhcpc"
#endif

/* pidfd prevents a recycled PID from receiving the DHCP renewal signal. */
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424
#endif
#ifndef SYS_close_range
#define SYS_close_range 436
#endif

typedef enum { REQ_SCAN, REQ_CONNECT, REQ_SAVED, REQ_DISCONNECT, REQ_FORGET } RequestKind;
typedef struct { RequestKind kind; XtWifiConnectRequest connect; int allow_current;
    bool profile;
    int64_t deadline; } Request;
typedef struct {
    pthread_mutex_t lock;
    pthread_t worker;
    atomic_int stop;
    atomic_uint runtime_hint, runtime_online_epoch, intent_epoch;
    atomic_int deliberate_disconnect;
    int started, wake[2], connect_reserved;
    struct {
        uint64_t scan_sequence, connect_sequence;
        int scan_result, connect_result;
        XtWifiSecurity candidate_security;
        bool scan, join, forget;
    } profiles;
    char interface[IFNAMSIZ], control[sizeof(((struct sockaddr_un *)0)->sun_path)];
    char state_dir[PATH_MAX], run_dir[PATH_MAX];
    unsigned timeout_ms;
    Request requests[REQUEST_COUNT];
    unsigned head, count;
    XtNetworkSnapshot snapshot;
} Network;
static Network net = {.lock = PTHREAD_MUTEX_INITIALIZER, .wake = {-1, -1},
                      .snapshot = {.current_security = XT_WIFI_UNSUPPORTED}};

typedef struct {
    int command, events, candidate, previous, enabled[MAX_OLD_NETWORKS];
    unsigned char enabled_is_saved_target[MAX_OLD_NETWORKS];
    unsigned enabled_count;
    int active, rollback_pending, associated, reapply_done, rollback_attempts;
    int reapply_inflight, manual_pending;
    int startup_lease_pending, startup_lease_failed, startup_network_id, link_interrupted;
    int lease_release_pending, lease_release_sent;
    char startup_ssid[33], release_ip[16], marker_ssid[33];
    int have_markers, marker_value;
    XtWifiSecurity marker_security;
    int64_t block_retry_at;
    int64_t startup_lease_deadline, candidate_release_at, lease_retry_at;
    XtWifiConnectRequest manual_request;
    unsigned reapply_attempts;
    int64_t reapply_after;
    int64_t connect_deadline, scan_deadline, poll_at;
    int64_t rollback_deadline, rollback_limit, rollback_retry_at;
    char previous_ssid[33], lease_ssid[33], verified_ip[16];
    XtWifiSecurity previous_security;
    bool profile_scan, profile_join, profile_deferred;
    int64_t deferred_deadline;
    int profile_error;
    int lease_id, scan_ready, startup_scan;
    int64_t next_saved_scan;
    XtWifiConnectRequest target;
    char dhcp_nonce[33];
    pid_t dhcp_pid;
    uint64_t dhcp_start;
    pid_t managed_dhcp_pid;
    unsigned dhcp_attempts;
    int dhcp_recovery_error;
    int64_t dhcp_retry_at, dhcp_reconcile_at;
    int64_t offline_since, gateway_probe_at, gateway_last_attempt;
    unsigned online_epoch, intent_epoch, gateway_failures, gateway_attempts;
    unsigned gateway_ifindex;
    uint32_t gateway_address;
    int offline_tracking, gateway_attempted;
} Worker;

static int64_t monotonic_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void erase(void *p, size_t n) { volatile unsigned char *b = p; while (n--) *b++ = 0; }
static void copy_text(char *out, size_t size, const char *in) {
    if (size) snprintf(out, size, "%s", in ? in : "");
}
/* An admitted command holds the net maintenance gate. Automatic retries
 * and passive status updates must never complete an owner's operation. */
static bool profile_finish_locked(RequestKind kind, int result)
{
    bool *pending = kind == REQ_SCAN ? &net.profiles.scan :
                    kind == REQ_FORGET ? &net.profiles.forget : &net.profiles.join;
    bool held = *pending;
    if (held) {
        *pending = false;
        uint64_t *seq;
        if (kind == REQ_SCAN) {
            seq = &net.profiles.scan_sequence;
            net.profiles.scan_result = result;
        } else if (kind == REQ_FORGET) {
            net.connect_reserved = 0;
            seq = &net.snapshot.forget_generation;
            net.snapshot.forget_result = result;
        } else {
            seq = &net.profiles.connect_sequence;
            net.profiles.connect_result = result;
        }
        if (!++*seq) ++*seq;
        ++net.snapshot.generation;
    }
    return held;
}

static void profile_finish(RequestKind kind, int result)
{
    pthread_mutex_lock(&net.lock);
    bool held = profile_finish_locked(kind, result);
    pthread_mutex_unlock(&net.lock);
    if (held) xt_station_change_end();
}

static void finish_scan(Worker *w, int result)
{
    if (!w->profile_scan) return;
    w->profile_scan = false;
    profile_finish(REQ_SCAN, result);
}

static void publish_locked(const char *status, const char *error) {
    if (status) copy_text(net.snapshot.status, sizeof(net.snapshot.status), status);
    if (error) copy_text(net.snapshot.error, sizeof(net.snapshot.error), error);
    /* Status text is not a change to the station identity or profile list.
     * A periodic DISCONNECTED message must not invalidate a selected row. */
}
static void publish(const char *status, const char *error) {
    pthread_mutex_lock(&net.lock);
    publish_locked(status,error);
    pthread_mutex_unlock(&net.lock);
}
static void set_scanning(int scanning) {
    pthread_mutex_lock(&net.lock);
    net.snapshot.scanning=scanning;
    ++net.snapshot.generation;
    pthread_mutex_unlock(&net.lock);
}
static void publish_connection_locked(const char *ssid,XtWifiSecurity security,const char *status,const char *error) {
    net.snapshot.connecting=ssid && ssid[0];
    net.profiles.candidate_security=net.snapshot.connecting ? security : XT_WIFI_UNSUPPORTED;
    copy_text(net.snapshot.connecting_ssid,sizeof(net.snapshot.connecting_ssid),ssid);
    ++net.snapshot.generation;
    publish_locked(status,error);
}
static void publish_connection(const char *ssid,XtWifiSecurity security,const char *status,const char *error) {
    pthread_mutex_lock(&net.lock);
    publish_connection_locked(ssid,security,status,error);
    pthread_mutex_unlock(&net.lock);
}
/* Never complete a command while its rollback is still in flight. The
 * result and the final connection fields belong to a single revision.
 * A deferred manual request owns a different admission slot. */
static void finish_join(Worker *w, int result, int saved)
{
    if (w->active || (!w->profile_join && saved < 0)) return;
    pthread_mutex_lock(&net.lock);
    publish_connection_locked(NULL, XT_WIFI_UNSUPPORTED, NULL, NULL);
    net.snapshot.automatic_connecting = 0;
    if (saved >= 0) net.snapshot.saved = saved;
    bool held = w->profile_join && profile_finish_locked(REQ_CONNECT, result);
    w->profile_join = false;
    pthread_mutex_unlock(&net.lock);
    if (held) xt_station_change_end();
}

static void auto_indicator(int enabled) {
    pthread_mutex_lock(&net.lock);
    net.snapshot.automatic_connecting=!!enabled; ++net.snapshot.generation;
    pthread_mutex_unlock(&net.lock);
}
static void connect_release_reservation(void) {
    pthread_mutex_lock(&net.lock); net.connect_reserved=0; pthread_mutex_unlock(&net.lock);
}
static int number(const char *s, int *out) {
    char *end;
    errno = 0;
    long value = strtol(s, &end, 10);
    if (end == s) return -EINVAL;
    while (*end == '\n' || *end == '\r') ++end;
    if (errno || *end || value < 0 || value > INT_MAX) return -EINVAL;
    *out = (int)value;
    return 0;
}
static int nibble(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static void hex_encode(const unsigned char *in, size_t length, char *out) {
    const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < length; ++i) { out[2*i] = hex[in[i] >> 4]; out[2*i+1] = hex[in[i] & 15]; }
    out[2*length] = 0;
}
static int hex_decode(const char *in, unsigned char *out, size_t cap) {
    size_t n = strlen(in);
    if (n % 2 || n / 2 > cap) return -EINVAL;
    for (size_t i = 0; i < n / 2; ++i) {
        int a = nibble((unsigned char)in[2*i]), b = nibble((unsigned char)in[2*i+1]);
        if (a < 0 || b < 0 || !(a || b)) return -EINVAL;
        out[i] = (unsigned char)((a << 4) | b);
    }
    return (int)(n / 2);
}
/* Decode wpa_supplicant's printable SSID escapes without shell interpretation. */
static int decode_ssid(const char *in, char out[XT_WIFI_SSID_BYTES + 1]) {
    size_t n = 0;
    while (*in) {
        unsigned char c = (unsigned char)*in++;
        if (c == '\\') {
            if (in[0] == 'x' && in[1] && in[2] && nibble(in[1]) >= 0 && nibble(in[2]) >= 0) {
                c = (unsigned char)((nibble(in[1]) << 4) | nibble(in[2])); in += 3;
            } else if (*in == '\\' || *in == '"') c = (unsigned char)*in++;
            else return -EINVAL;
        }
        if (!c || c < 32 || c == 127 || n == XT_WIFI_SSID_BYTES) return -EINVAL;
        out[n++] = (char)c;
    }
    out[n] = 0;
    return 0;
}
static XtWifiSecurity security(const char *s) {
    if (strstr(s, "EAP")) return XT_WIFI_ENTERPRISE;
    if (strstr(s, "WEP")) return XT_WIFI_WEP;
    if (strstr(s, "OWE")) return XT_WIFI_UNSUPPORTED;
    if (strstr(s, "SAE") && !strstr(s, "PSK")) return XT_WIFI_SAE;
    /* Transition beacons with PSK retain the existing WPA2 join and profile identity. */
    if (strstr(s, "PSK")) return strstr(s, "WPA2") || strstr(s, "RSN") ? XT_WIFI_WPA2_PSK : XT_WIFI_WPA_PSK;
    if (strstr(s, "WPA") || strstr(s, "RSN")) return XT_WIFI_UNSUPPORTED;
    return XT_WIFI_OPEN;
}
static int compare_ap(const void *a, const void *b) {
    const XtWifiAccessPoint *x = a, *y = b;
    if (x->signal_dbm != y->signal_dbm) return x->signal_dbm < y->signal_dbm ? 1 : -1;
    return strcmp(x->ssid, y->ssid);
}
static int valid_bssid(const char *s) {
    if (strlen(s) != 17) return 0;
    for (int i = 0; i < 17; ++i) if (i % 3 == 2 ? s[i] != ':' : nibble(s[i]) < 0) return 0;
    return 1;
}
static int saved_index(const char *ssid, XtWifiSecurity security);
static int saved_usable(const char *ssid, XtWifiSecurity security);
static int saved_status(const char *ssid, XtWifiSecurity security);
static void parse_scan(char *text) {
    XtWifiAccessPoint aps[XT_WIFI_MAX_APS];
    size_t count = 0;
    char *save, *line = strtok_r(text, "\n", &save);
    while ((line = strtok_r(NULL, "\n", &save))) {
        char *fields[5]; fields[0] = line;
        int columns = 1;
        for (char *p = line; *p && columns < 5; ++p) if (*p == '\t') { *p = 0; fields[columns++] = p + 1; }
        if (columns != 5 || !valid_bssid(fields[0])) continue;
        XtWifiAccessPoint ap = {0};
        if (decode_ssid(fields[4], ap.ssid) || !ap.ssid[0]) continue;
        char *end; long signal = strtol(fields[2], &end, 10);
        if (end == fields[2] || *end || signal < -200 || signal > 0) continue;
        ap.signal_dbm = (int)signal; ap.security = security(fields[3]);
        copy_text(ap.bssid, sizeof(ap.bssid), fields[0]);
        ap.saved = saved_status(ap.ssid,ap.security);
        size_t at;
        for (at = 0; at < count; ++at)
            if (!strcmp(aps[at].ssid, ap.ssid) && aps[at].security == ap.security) break;
        if (at < count) { if (ap.signal_dbm > aps[at].signal_dbm) aps[at] = ap; }
        else if (count < XT_WIFI_MAX_APS) aps[count++] = ap;
        else {
            size_t weakest = 0;
            for (size_t i = 1; i < count; ++i) if (aps[i].saved < aps[weakest].saved ||
                    (aps[i].saved == aps[weakest].saved && aps[i].signal_dbm < aps[weakest].signal_dbm)) weakest = i;
            if (ap.saved > aps[weakest].saved ||
                (ap.saved == aps[weakest].saved && ap.signal_dbm > aps[weakest].signal_dbm)) aps[weakest] = ap;
        }
    }
    qsort(aps, count, sizeof(*aps), compare_ap);
    pthread_mutex_lock(&net.lock);
    memcpy(net.snapshot.aps, aps, count * sizeof(*aps));
    net.snapshot.ap_count = count; net.snapshot.scanning = 0;
    ++net.snapshot.generation;
    publish_locked("Scan complete", NULL);
    pthread_mutex_unlock(&net.lock);
}
static int validate_request(const XtWifiConnectRequest *r) {
    if (!r || !memchr(r->ssid, 0, sizeof(r->ssid)) || !r->ssid[0] ||
        !memchr(r->password, 0, sizeof(r->password)) || (r->hidden != 0 && r->hidden != 1)) return -EINVAL;
    for (const unsigned char *p = (const unsigned char *)r->ssid; *p; ++p)
        if (*p < 32 || *p == 127) return -EINVAL;
    if (r->security == XT_WIFI_OPEN) return r->password[0] ? -EINVAL : 0;
    if (r->security != XT_WIFI_WPA_PSK && r->security != XT_WIFI_WPA2_PSK) return -ENOTSUP;
    size_t n = strlen(r->password);
    if (n == 64) {
        for (size_t i = 0; i < n; ++i) if (nibble(r->password[i]) < 0) return -EINVAL;
        return 0;
    }
    if (n < 8 || n > 63) return -EINVAL;
    for (size_t i = 0; i < n; ++i) if ((unsigned char)r->password[i] < 32 || (unsigned char)r->password[i] == 127) return -EINVAL;
    return 0;
}
static int make_psk(XtWifiConnectRequest *r) {
    if (r->security == XT_WIFI_OPEN || strlen(r->password) == 64) return 0;
    unsigned char key[32];
    int result = station_psk(r->password, r->ssid, key);
    erase(r->password, sizeof(r->password));
    if (!result) hex_encode(key, sizeof(key), r->password);
    erase(key, sizeof(key));
    return result ? -EIO : 0;
}

/* Linux abstract client sockets leave no files after crashes. Separate request
 * and attached-event sockets prevent unsolicited events consuming replies. */
static int open_control(unsigned serial) {
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -errno;
    struct sockaddr_un local = {.sun_family = AF_UNIX}, remote = {.sun_family = AF_UNIX};
    int n = snprintf(local.sun_path + 1, sizeof(local.sun_path) - 1, "xiaotai-wifi-%ld-%u", (long)getpid(), serial);
    if (n <= 0 || (size_t)n >= sizeof(local.sun_path) - 1) { close(fd); return -EINVAL; }
    copy_text(remote.sun_path, sizeof(remote.sun_path), net.control);
    if (bind(fd, (struct sockaddr *)&local, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n)) ||
        connect(fd, (struct sockaddr *)&remote, sizeof(remote))) { int result = -errno; close(fd); return result; }
    return fd;
}
static int receive_reply(int fd, char *reply, size_t capacity, int shutdown) {
    int64_t deadline = monotonic_ms() + COMMAND_TIMEOUT_MS;
    while (monotonic_ms() < deadline) {
        if (!shutdown && atomic_load(&net.stop)) return -ECANCELED;
        struct pollfd p = {fd, POLLIN, 0};
        int polled = poll(&p, 1, 50);
        if (polled < 0 && errno == EINTR) continue;
        if (polled < 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL))) return -EIO;
        if (!(p.revents & POLLIN)) continue;
        ssize_t got = recv(fd, reply, capacity - 1, MSG_TRUNC);
        if (got < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (got < 0) return -EIO;
        if ((size_t)got >= capacity) return -EMSGSIZE;
        reply[got] = 0;
        return 0;
    }
    return -ETIMEDOUT;
}
static int command_fd(int fd, const char *request, char *reply, size_t capacity, int shutdown) {
    if (fd < 0 || capacity < 2) return -ENOTCONN;
    if (!shutdown && atomic_load(&net.stop)) return -ECANCELED;
    size_t length = strlen(request);
    if (send(fd, request, length, MSG_NOSIGNAL) != (ssize_t)length) return -EIO;
    return receive_reply(fd, reply, capacity, shutdown);
}
static int command(Worker *w, const char *request, char *reply, size_t capacity, int shutdown) {
    int result = command_fd(w->command, request, reply, capacity, shutdown);
    /* A late datagram after a timeout must never answer the next command. */
    if (result && w->command >= 0) { close(w->command); w->command = -1; }
    return result;
}
static int ok(Worker *w, const char *request, int shutdown) {
    char reply[256];
    int result = command(w, request, reply, sizeof(reply), shutdown);
    return result ? result : strcmp(reply, "OK\n") && strcmp(reply, "OK") ? -EIO : 0;
}
static int network_command(Worker *w, const char *verb, int id, int shutdown) {
    char request[64]; snprintf(request, sizeof(request), "%s %d", verb, id);
    return ok(w, request, shutdown);
}
static int get_ipv4(char out[16]) {
    out[0] = 0;
    struct ifaddrs *addresses;
    if (getifaddrs(&addresses)) return 0;
    for (struct ifaddrs *p = addresses; p; p = p->ifa_next)
        if (p->ifa_addr && p->ifa_addr->sa_family == AF_INET && !strcmp(p->ifa_name, net.interface) &&
            (p->ifa_flags & IFF_UP)) {
            const struct sockaddr_in *a = (const struct sockaddr_in *)p->ifa_addr;
            if (a->sin_addr.s_addr && inet_ntop(AF_INET, &a->sin_addr, out, 16)) break;
        }
    freeifaddrs(addresses);
    return out[0] != 0;
}
static XtWifiSecurity associated_security(const char *status) {
    const char *prefix="key_mgmt=";
    const char *key=!strncmp(status,prefix,strlen(prefix)) ? status : strstr(status,"\nkey_mgmt=");
    if (!key) return XT_WIFI_UNSUPPORTED;
    key+=(*key=='\n')+strlen(prefix);
    size_t n=strcspn(key,"\r\n");
    if (n==4 && !strncmp(key,"NONE",n)) {
        int wep=!strncmp(status,"pairwise_cipher=WEP",19) || !strncmp(status,"group_cipher=WEP",16) ||
            strstr(status,"\npairwise_cipher=WEP") || strstr(status,"\ngroup_cipher=WEP");
        return wep?XT_WIFI_UNSUPPORTED:XT_WIFI_OPEN;
    }
    if (n==7 && !strncmp(key,"WPA-PSK",n)) return XT_WIFI_WPA_PSK;
    if ((n==8 && !strncmp(key,"WPA2-PSK",n)) || (n==15 && !strncmp(key,"WPA2-PSK-SHA256",n)))
        return XT_WIFI_WPA2_PSK;
    return XT_WIFI_UNSUPPORTED;
}
static void parse_status(char *reply, int *id, int *completed, char ssid[33]) {
    *id = -1; *completed = 0; ssid[0] = 0;
    char *save;
    for (char *line = strtok_r(reply, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (!strncmp(line, "id=", 3)) (void)number(line + 3, id);
        else if (!strcmp(line, "wpa_state=COMPLETED")) *completed = 1;
        else if (!strncmp(line, "ssid=", 5) && decode_ssid(line + 5, ssid)) ssid[0] = 0;
    }
}
/* Read-only gateway evidence. Missing routes/neighbours, incomplete replies and
 * all states other than exact NUD_FAILED are deliberately not recovery proof. */
static int default_gateway_parse(const char *text, size_t bytes, const char *interface, uint32_t *gateway) {
    int found=0, ambiguous=0;unsigned long best_metric=ULONG_MAX;uint32_t selected=0;
    for(size_t at=0;at<bytes;) {
        const char *end=memchr(text+at,'\n',bytes-at);size_t length=end?(size_t)(end-text)-at:bytes-at;
        if(length>=512||memchr(text+at,0,length))return -EPROTO;
        char line[512],name[IFNAMSIZ],extra;memcpy(line,text+at,length);line[length]=0;
        unsigned long destination,address,reference,use,metric,mask,mtu,window,irtt;unsigned flags_value;
        int fields=sscanf(line,"%15s %lx %lx %x %lu %lu %lu %lx %lu %lu %lu %c",name,&destination,&address,
            &flags_value,&reference,&use,&metric,&mask,&mtu,&window,&irtt,&extra);
        if(fields==11&&!strcmp(name,interface)&&!destination&&!mask&&(flags_value&3u)==3u&&address&&address<=UINT32_MAX) {
            if(!found||metric<best_metric){found=1;ambiguous=0;best_metric=metric;selected=(uint32_t)address;}
            else if(metric==best_metric&&selected!=(uint32_t)address)ambiguous=1;
        }
        at+=length+(end?1u:0u);
    }
    if(!found||ambiguous)return -ENOENT;
    *gateway=selected;return 0;
}
static int default_gateway(uint32_t *gateway) {
    char text[16385];size_t bytes=0;int fd=open("/proc/net/route",O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0)return -errno;
    while(bytes<sizeof(text)-1u&&!atomic_load(&net.stop)) {
        ssize_t n=read(fd,text+bytes,sizeof(text)-1u-bytes);
        if(n<0&&errno==EINTR)continue;
        if(n<0){int result=-errno;close(fd);return result;}
        if(!n)break;
        bytes+=(size_t)n;
    }
    close(fd);
    if(atomic_load(&net.stop))return -ECANCELED;
    if(bytes==sizeof(text)-1u)return -E2BIG;
    text[bytes]=0;return default_gateway_parse(text,bytes,net.interface,gateway);
}
static int neighbor_reply_failed(const void *data, size_t bytes, unsigned sequence, unsigned ifindex, uint32_t gateway) {
    if(bytes>INT_MAX)return 0;
    int remaining=(int)bytes,found=0,failed=0;
    for(const struct nlmsghdr *header=data;NLMSG_OK(header,remaining);header=NLMSG_NEXT(header,remaining)) {
        if(header->nlmsg_seq!=sequence)continue;
        if(header->nlmsg_type==NLMSG_ERROR||header->nlmsg_type==NLMSG_DONE)return 0;
        if(header->nlmsg_type!=RTM_NEWNEIGH||header->nlmsg_len<NLMSG_LENGTH(sizeof(struct ndmsg))||
           (header->nlmsg_flags&NLM_F_MULTI))return 0;
        const struct ndmsg *neighbor=NLMSG_DATA(header);
        if(neighbor->ndm_family!=AF_INET||(unsigned)neighbor->ndm_ifindex!=ifindex||(neighbor->ndm_flags&NTF_PROXY))continue;
        int length=(int)header->nlmsg_len-(int)NLMSG_LENGTH(sizeof(*neighbor));int destination=0;
        const struct rtattr *attribute=(const struct rtattr *)((const char *)neighbor+NLMSG_ALIGN(sizeof(*neighbor)));
        for(;RTA_OK(attribute,length);attribute=RTA_NEXT(attribute,length)) {
            if(attribute->rta_type==NDA_DST) {
                if(destination||RTA_PAYLOAD(attribute)!=sizeof(gateway))return 0;
                destination=memcmp(RTA_DATA(attribute),&gateway,sizeof(gateway))?2:1;
            }
        }
        if(length)return 0;
        if(destination==1){++found;failed=neighbor->ndm_state==NUD_FAILED;}
    }
    return !remaining&&found==1&&failed;
}
static int gateway_neighbor_failed(unsigned *ifindex, uint32_t *gateway) {
    if(atomic_load(&net.stop)||default_gateway(gateway))return 0;
    struct ifreq query={0};
    memcpy(query.ifr_name,net.interface,sizeof(query.ifr_name));
    int control=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
    if(control<0)return 0;
    int index_rc=ioctl(control,SIOCGIFINDEX,&query);
    close(control);
    if(index_rc<0 || query.ifr_ifindex<=0)return 0;
    *ifindex=(unsigned)query.ifr_ifindex;
    int fd=socket(AF_NETLINK,SOCK_RAW|SOCK_CLOEXEC|SOCK_NONBLOCK,NETLINK_ROUTE);
    if(fd<0)return 0;
    struct sockaddr_nl local={.nl_family=AF_NETLINK},kernel={.nl_family=AF_NETLINK};
    struct {struct nlmsghdr header;struct ndmsg neighbor;char attribute[RTA_SPACE(sizeof(uint32_t))];} request={0};
    request.header.nlmsg_len=NLMSG_LENGTH(sizeof(request.neighbor))+RTA_SPACE(sizeof(uint32_t));
    request.header.nlmsg_type=RTM_GETNEIGH;request.header.nlmsg_flags=NLM_F_REQUEST;request.header.nlmsg_seq=1;
    request.neighbor.ndm_family=AF_INET;request.neighbor.ndm_ifindex=(int)*ifindex;
    struct rtattr *destination=(struct rtattr *)request.attribute;destination->rta_type=NDA_DST;
    destination->rta_len=RTA_LENGTH(sizeof(uint32_t));memcpy(RTA_DATA(destination),gateway,sizeof(*gateway));
    if(bind(fd,(struct sockaddr *)&local,sizeof(local))||
       sendto(fd,&request,request.header.nlmsg_len,MSG_DONTWAIT,(struct sockaddr *)&kernel,sizeof(kernel))!=(ssize_t)request.header.nlmsg_len){close(fd);return 0;}
    int result=0;int64_t deadline=monotonic_ms()+100;
    while(!atomic_load(&net.stop)) {
        int64_t left=deadline-monotonic_ms();if(left<=0)break;
        struct pollfd p={fd,POLLIN,0};int ready=poll(&p,1,(int)left);
        if(ready<0&&errno==EINTR)continue;
        if(ready<=0||!(p.revents&POLLIN))break;
        union {struct nlmsghdr alignment;unsigned char bytes[8192];} reply;
        struct sockaddr_nl sender={0};struct iovec vector={reply.bytes,sizeof(reply.bytes)};
        struct msghdr message={.msg_name=&sender,.msg_namelen=sizeof(sender),.msg_iov=&vector,.msg_iovlen=1};
        ssize_t bytes=recvmsg(fd,&message,MSG_DONTWAIT|MSG_TRUNC);
        if(bytes<0&&(errno==EINTR||errno==EAGAIN))continue;
        if(bytes>0&&(size_t)bytes<=sizeof(reply.bytes)&&!(message.msg_flags&MSG_TRUNC)&&
           message.msg_namelen>=sizeof(sender)&&sender.nl_family==AF_NETLINK&&!sender.nl_pid)
            result=neighbor_reply_failed(reply.bytes,(size_t)bytes,1,*ifindex,*gateway);
        break;
    }
    close(fd);return atomic_load(&net.stop)?0:result;
}
/* Caller holds net.lock only around the final nonblocking send, never replies,
 * file/netlink probes or sleeps. Manual requests linearize before/after it. */
static int recovery_idle_locked(const Worker *w, unsigned intent) {
    unsigned hint=atomic_load(&net.runtime_hint);
    return net.started&&!atomic_load(&net.stop)&&(hint&RUNTIME_REPORTED)&&!(hint&(XT_WIFI_PATH_CONFIRMED|XT_WIFI_HOLD_LINK))&&
        !atomic_load(&net.deliberate_disconnect)&&intent==atomic_load(&net.intent_epoch)&&
        !net.count&&!net.connect_reserved&&!net.snapshot.connecting&&!net.snapshot.scanning&&
        !net.snapshot.automatic_connecting&&net.snapshot.state==XT_NETWORK_CONNECTED&&net.snapshot.has_ip&&
        w->command>=0&&w->events>=0&&!w->active&&!w->rollback_pending&&!w->scan_deadline&&
        !w->manual_pending&&!w->reapply_inflight&&w->reapply_done;
}
static void gateway_recovery(Worker *w) {
    int64_t now=monotonic_ms();unsigned online_epoch=atomic_load(&net.runtime_online_epoch);
    unsigned intent=atomic_load(&net.intent_epoch),hint=atomic_load(&net.runtime_hint);
    if(online_epoch!=w->online_epoch||(hint&XT_WIFI_PATH_CONFIRMED)) {
        w->online_epoch=online_epoch;w->gateway_attempts=0;w->offline_tracking=0;w->gateway_failures=0;
    }
    if(intent!=w->intent_epoch){w->intent_epoch=intent;w->offline_tracking=0;w->gateway_failures=0;}
    if(!(hint&RUNTIME_REPORTED)||(hint&XT_WIFI_PATH_CONFIRMED)){w->offline_tracking=0;w->gateway_failures=0;return;}
    if(!w->offline_tracking){w->offline_tracking=1;w->offline_since=now;w->gateway_probe_at=now;}
    pthread_mutex_lock(&net.lock);int idle=recovery_idle_locked(w,intent);pthread_mutex_unlock(&net.lock);
    if(!idle){w->gateway_failures=0;w->gateway_probe_at=now+GATEWAY_PROBE_MS;return;}
    if(now-w->offline_since<GATEWAY_OFFLINE_MS){w->gateway_failures=0;return;}
    if(now<w->gateway_probe_at||w->gateway_attempts>=GATEWAY_MAX_ATTEMPTS)return;
    w->gateway_probe_at=now+GATEWAY_PROBE_MS;
    char reply[4096],ssid[33],ip[16];int id,completed;
    if(command(w,"STATUS",reply,sizeof(reply),0)){w->gateway_failures=0;return;}
    parse_status(reply,&id,&completed,ssid);
    if(!completed||!get_ipv4(ip)){w->gateway_failures=0;return;}
    unsigned ifindex=0;uint32_t gateway=0;
    if(gateway_neighbor_failed(&ifindex,&gateway)!=1){w->gateway_failures=0;return;}
    if(ifindex!=w->gateway_ifindex||gateway!=w->gateway_address)w->gateway_failures=0;
    w->gateway_ifindex=ifindex;w->gateway_address=gateway;
    if(w->gateway_failures<3)++w->gateway_failures;
    if(w->gateway_failures<3||(w->gateway_attempted&&now-w->gateway_last_attempt<GATEWAY_RETRY_MS))return;
    pthread_mutex_lock(&net.lock);
    idle=recovery_idle_locked(w,intent)&&online_epoch==atomic_load(&net.runtime_online_epoch);
    int sent=0;
    if(idle) {
        w->gateway_attempted=1;w->gateway_last_attempt=monotonic_ms();++w->gateway_attempts;w->gateway_failures=0;
        sent=send(w->command,"REASSOCIATE",11,MSG_NOSIGNAL|MSG_DONTWAIT)==11?1:-1;
    }
    pthread_mutex_unlock(&net.lock);
    if(!sent){w->gateway_failures=0;return;}
    int result=sent<0?-EIO:receive_reply(w->command,reply,sizeof(reply),0);
    if(result&&w->command>=0){close(w->command);w->command=-1;}
    fprintf(stderr,"[wifi] failed gateway neighbor: reassociation attempt %u/%u result=%d\n",w->gateway_attempts,GATEWAY_MAX_ATTEMPTS,
        result?result:strcmp(reply,"OK\n")&&strcmp(reply,"OK")?-EIO:0);
    w->poll_at=0;
}
#include "network_profiles.h"

/* Only the worker uses this metadata. Retrieve secrets for one attempt on demand;
 * the UI receives only whether a matching credential is usable. */
typedef struct {
    char ssid[XT_WIFI_SSID_BYTES + 1];
    XtWifiSecurity security;
    int rejected, hidden;
    int64_t retry_after;
} SavedNetwork;
static SavedNetwork known[WIFI_HISTORY_LIMIT];
static int known_count;

static int saved_index(const char *ssid, XtWifiSecurity security) {
    for (int i=0;i<known_count;++i)
        if (security==known[i].security && !strcmp(ssid,known[i].ssid)) return i;
    return -1;
}
static int saved_usable(const char *ssid, XtWifiSecurity security) {
    int i=saved_index(ssid,security);
    return i>=0 && !known[i].rejected;
}
static int saved_status(const char *ssid, XtWifiSecurity security) {
    int i=saved_index(ssid,security);
    return i<0?0:known[i].rejected?2:1;
}
static void refresh_saved_rows_locked(void) {
    for (size_t i=0;i<net.snapshot.ap_count;++i) {
        XtWifiAccessPoint *ap=&net.snapshot.aps[i];
        ap->saved=saved_status(ap->ssid,ap->security);
    }
    ++net.snapshot.generation;
}
static int reload_saved(const XtWifiConnectRequest *confirmed) {
    XtWifiConnectRequest profiles[WIFI_HISTORY_LIMIT];
    SavedNetwork updated[WIFI_HISTORY_LIMIT]={0};
    int count=load_profiles(profiles);
    if (count>=0) {
        for (int i=0;i<count;++i) {
            int old=saved_index(profiles[i].ssid,profiles[i].security);
            if (old>=0) updated[i]=known[old];
            copy_text(updated[i].ssid,sizeof(updated[i].ssid),profiles[i].ssid);
            updated[i].security=profiles[i].security; updated[i].hidden=profiles[i].hidden;
            if (confirmed && confirmed->security==updated[i].security && !strcmp(confirmed->ssid,updated[i].ssid)) {
                updated[i].rejected=0; updated[i].retry_after=0;
            }
        }
        pthread_mutex_lock(&net.lock);
        memcpy(known,updated,sizeof(known)); known_count=count;
        refresh_saved_rows_locked();
        pthread_mutex_unlock(&net.lock);
    }
    erase(profiles,sizeof(profiles));
    return count;
}
static int saved_credential(const char *ssid, XtWifiSecurity security, XtWifiConnectRequest *out) {
    XtWifiConnectRequest profiles[WIFI_HISTORY_LIMIT];
    int count=load_profiles(profiles), result=count<0?count:-ENOENT;
    for (int i=0;i<count;++i) {
        if (profiles[i].security==security && !strcmp(profiles[i].ssid,ssid)) {
            *out=profiles[i]; result=0; break;
        }
    }
    erase(profiles,sizeof(profiles));
    return result;
}
static int visible_saved(void) {
    int preferred=-1;
    int64_t now=monotonic_ms();
    pthread_mutex_lock(&net.lock);
    for (size_t i=0;i<net.snapshot.ap_count;++i) {
        XtWifiAccessPoint *ap=&net.snapshot.aps[i];
        int index=saved_index(ap->ssid,ap->security);
        if (index>=0 && !known[index].rejected && known[index].retry_after<=now &&
            (preferred<0 || index<preferred)) preferred=index;
    }
    pthread_mutex_unlock(&net.lock);
    /* Only the user's last explicitly hidden network may need a directed
     * probe. Never probe an entire history of hidden SSIDs. */
    if (preferred<0 && known_count>0 && known[0].hidden &&
        !known[0].rejected && known[0].retry_after<=now) return 0;
    return preferred;
}
/* Match the daemon argv, never a shell command or a PID guessed from ps text. */
/* 0: another interface/process, 1: OEM persistent, 2: exact OEM one-shot,
 * 3: our persistent daemon, -1: same-interface unknown arguments. */
static int dhcp_arguments(const char *bytes, size_t length, const char *interface) {
    if (!length || bytes[length-1] || strnlen(bytes,length)==length) return 0;
    const char *base=strrchr(bytes,'/'); base=base?base+1:bytes;
    if (strcmp(base,"udhcpc")) return 0;
    const char *p=bytes+strlen(bytes)+1, *end=bytes+length;
    int ifaces=0, match=0, t=0, a=0, b=0, q=0, f=0, pidfiles=0, unknown=0;
    while(p<end) {
        size_t n=strnlen(p,(size_t)(end-p)); if(p+n==end) return 0;
        if(!strcmp(p,"-i") || !strcmp(p,"-T") || !strcmp(p,"-A") || !strcmp(p,"-p")) {
            char option=p[1]; p+=n+1; if(p>=end) return 0;
            n=strnlen(p,(size_t)(end-p)); if(p+n==end) return 0;
            if(option=='i') { ++ifaces; match|=!strcmp(p,interface); }
            else if(option=='T') { ++t; if(strcmp(p,"1")) unknown=1; }
            else if(option=='A') { ++a; if(strcmp(p,"0")) unknown=1; }
            else {
                char expected[PATH_MAX]; ++pidfiles;
                int len=snprintf(expected,sizeof(expected),"%s/udhcpc-%s.pid",net.run_dir,interface);
                if(len<0 || (size_t)len>=sizeof(expected) || strcmp(p,expected)) unknown=1;
            }
        } else if(!strncmp(p,"-i",2) && p[2]) { ++ifaces; match|=!strcmp(p+2,interface); }
        else if(!strcmp(p,"-b")) ++b;
        else if(!strcmp(p,"-q")) ++q;
        else if(!strcmp(p,"-f")) ++f;
        else unknown=1;
        p+=n+1;
    }
    if(!match) return 0;
    if(ifaces!=1 || unknown) return -1;
    if(!t && !a && !b && !q && !f && !pidfiles) return 1;
    if(!t && !a && !b && !q && f==1 && pidfiles==1) return 3;
    return !f && !pidfiles && t==1 && a==1 && b==1 && q==1 ? 2 : -1;
}
static int process_starttime(pid_t pid, uint64_t *start) {
    char path[64], data[4096]; snprintf(path,sizeof(path),"/proc/%ld/stat",(long)pid);
    int fd=open(path,O_RDONLY|O_CLOEXEC); if(fd<0) return -errno;
    ssize_t n=read(fd,data,sizeof(data)-1); int error=errno; close(fd);
    if(n<=0) return n<0?-error:-EIO;
    data[n]=0; char *end=strrchr(data,')'); if(!end || end[1]!=' ') return -EINVAL;
    char *save=NULL, *field=strtok_r(end+2," ",&save);
    if(field && (!strcmp(field,"Z") || !strcmp(field,"X"))) return -ESRCH;
    for(int i=1;field && i<20;++i) field=strtok_r(NULL," ",&save);
    if(!field) return -EINVAL;
    errno=0; char *tail; unsigned long long value=strtoull(field,&tail,10);
    if(errno || tail==field || (*tail && *tail!='\n')) return -EINVAL;
    *start=(uint64_t)value; return 0;
}
static int runtime_directory(void);
/* Only reap our own child. Do not overwrite a still-live pid on a
 * second spawn or wait for an external DHCP owner on shutdown. */
static int dhcp_reap(Worker *w)
{
    if (w->managed_dhcp_pid <= 0) return 0;
    pid_t rc;
    do { rc = waitpid(w->managed_dhcp_pid, NULL, WNOHANG); } while (rc < 0 && errno == EINTR);
    if (rc == w->managed_dhcp_pid || (rc < 0 && errno == ECHILD)) {
        w->managed_dhcp_pid = 0;
        return 0;
    }
    return rc < 0 ? -errno : -EAGAIN;
}
static void dhcp_abort_spawn(Worker *w, int pidfd)
{
    if (pidfd >= 0 && syscall(SYS_pidfd_send_signal, pidfd, SIGTERM, NULL, 0) == 0) {
        struct pollfd child = {pidfd, POLLIN, 0};
        (void)poll(&child, 1, 250);
    }
    (void)dhcp_reap(w);
}
static int dhcp_spawn_owner(Worker *w) {
    int pending = dhcp_reap(w);
    if (pending) return pending;
    int dir=runtime_directory(); if(dir<0) return dir;
    /* Do not create an owner when the kernel cannot signal it without a PID
     * reuse race. Signal 0 is a permission/existence check, not a signal. */
    int probe=(int)syscall(SYS_pidfd_open,getpid(),0);
    if(probe<0) { int error=errno;close(dir);return -error; }
    if(syscall(SYS_pidfd_send_signal,probe,0,NULL,0)<0) { int error=errno;close(probe);close(dir);return -error; }
    close(probe);
    char name[64],pidfile[PATH_MAX];
    snprintf(name,sizeof(name),"udhcpc-%s.pid",net.interface);
    int n=snprintf(pidfile,sizeof(pidfile),"%s/%s",net.run_dir,name);
    if(n<0 || (size_t)n>=sizeof(pidfile)) { close(dir); return -ENAMETOOLONG; }
    struct stat st;
    if(!fstatat(dir,name,&st,AT_SYMLINK_NOFOLLOW)) {
        if(!S_ISREG(st.st_mode) || st.st_uid!=geteuid() || st.st_nlink!=1 || (st.st_mode&022)) { close(dir); return -EPERM; }
        if(unlinkat(dir,name,0)) { int error=errno; close(dir); return -error; }
    } else if(errno!=ENOENT) { int error=errno; close(dir); return -error; }
    struct rlimit fd_limit;
    unsigned long max_fd=1048576;
    if(!getrlimit(RLIMIT_NOFILE,&fd_limit) && fd_limit.rlim_cur!=RLIM_INFINITY) max_fd=(unsigned long)fd_limit.rlim_cur;
    if(max_fd>(unsigned long)INT_MAX+1UL) max_fd=(unsigned long)INT_MAX+1UL;
    char *args[]={(char *)"udhcpc",(char *)"-i",net.interface,(char *)"-p",pidfile,(char *)"-f",NULL};
    char *environment[6]={(char *)"PATH=/sbin:/bin:/usr/sbin:/usr/bin",(char *)"TZ=" APP_DHCP_TIMEZONE,NULL};
    pid_t child=fork();
    if(child==0) {
        /* The product has other threads with vendor media/network FDs. Only
         * async-signal-safe operations are permitted between fork and exec. */
        if(setsid()<0) _exit(127);
        int null_fd=open("/dev/null",O_RDWR|O_CLOEXEC);
        if(null_fd<0) _exit(127);
        for(int fd=0;fd<3;++fd) {
            if(null_fd==fd) { if(fcntl(fd,F_SETFD,0)<0) _exit(127); }
            else if(dup2(null_fd,fd)<0) _exit(127);
        }
        if(syscall(SYS_close_range,3u,~0u,0)<0)
            for(unsigned long fd=3;fd<max_fd;++fd) close((int)fd);
        execve(APP_UDHCPC_PATH,args,environment);
        _exit(127);
    }
    if(child<0) { int error=errno; close(dir); return -error; }
    w->managed_dhcp_pid=child;
    int childfd=(int)syscall(SYS_pidfd_open,child,0);
    if(childfd<0) {
        int error=errno; close(dir);
        /* Free the directory descriptor and retry. Never signal a bare PID:
         * a different component may reap children asynchronously. */
        childfd=(int)syscall(SYS_pidfd_open,child,0);
        if(childfd>=0) { dhcp_abort_spawn(w, childfd); close(childfd); }
        else fprintf(stderr,"[wifi] unable to safely stop newly started DHCP owner\n");
        return -error;
    }
    int result=-ETIMEDOUT; int64_t limit=monotonic_ms()+2000;
    while(monotonic_ms()<limit && !atomic_load(&net.stop)) {
        int fd=openat(dir,name,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
        if(fd>=0) {
            char text[32]={0}; ssize_t len=fstat(fd,&st)?-1:read(fd,text,sizeof(text)-1); close(fd);
            int parsed=-1;
            if(len>0 && S_ISREG(st.st_mode) && st.st_uid==geteuid() && st.st_nlink==1 && !(st.st_mode&022) &&
               !number(text,&parsed) && parsed==child) { result=0; break; }
        }
        if(waitpid(child,NULL,WNOHANG)==child) { w->managed_dhcp_pid=0; result=-ECHILD; break; }
        struct timespec pause={0,20000000L}; nanosleep(&pause,NULL);
    }
    if (result && w->managed_dhcp_pid == child) dhcp_abort_spawn(w, childfd);
    close(childfd); close(dir); return result;
}
static int dhcp_own_pidfile_valid(pid_t pid) {
    int dir=runtime_directory(); if(dir<0) return dir;
    char name[64],text[32]={0}; snprintf(name,sizeof(name),"udhcpc-%s.pid",net.interface);
    int fd=openat(dir,name,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC); close(dir);
    if(fd<0) return -errno;
    struct stat st; ssize_t n=fstat(fd,&st)?-1:read(fd,text,sizeof(text)-1); close(fd);
    int parsed=-1;
    if(n<=0 || !S_ISREG(st.st_mode) || st.st_uid!=geteuid() || st.st_nlink!=1 || (st.st_mode&022) ||
       number(text,&parsed) || parsed!=pid) return -EPERM;
    return 0;
}
static int dhcp_stop_own(Worker *w, pid_t pid, uint64_t start) {
    uint64_t now;
    if(dhcp_own_pidfile_valid(pid) || process_starttime(pid,&now) || now!=start) return -EPERM;
    int pidfd=(int)syscall(SYS_pidfd_open,pid,0); if(pidfd<0) return -errno;
    if(process_starttime(pid,&now) || now!=start) { close(pidfd); return -ESRCH; }
    if(syscall(SYS_pidfd_send_signal,pidfd,SIGTERM,NULL,0)<0) { int error=errno;close(pidfd);return -error; }
    struct pollfd p={pidfd,POLLIN,0};
    int result; do { result=poll(&p,1,2000); } while(result<0 && errno==EINTR);
    close(pidfd);
    if(result<=0) return result==0?-ETIMEDOUT:-errno;
    if (w->managed_dhcp_pid == pid) (void)dhcp_reap(w);
    return 0;
}
static int dhcp_probe(Worker *w, pid_t *pid, uint64_t *start, int allow_spawn, bool *rescan) {
    DIR *dir=opendir("/proc"); if(!dir) return -errno;
    struct dirent *entry; pid_t plain=0,managed=0; int ambiguous=0; uint64_t plain_start=0,managed_start=0;
    while((entry=readdir(dir))) {
        int id; if(number(entry->d_name,&id) || id<=1) continue;
        char path[64], args[2048]; snprintf(path,sizeof(path),"/proc/%d/cmdline",id);
        int fd=open(path,O_RDONLY|O_CLOEXEC); if(fd<0) continue;
        struct stat st; ssize_t n=fstat(fd,&st)?-1:read(fd,args,sizeof(args)); close(fd);
        if(n<=0 || st.st_uid!=geteuid()) continue;
        int kind=dhcp_arguments(args,(size_t)n,net.interface);
        if(kind<0 || (kind==1 && plain) || (kind==3 && managed)) ambiguous=1;
        else if(kind==1 || kind==3) {
            uint64_t born;
            if((kind==3 && dhcp_own_pidfile_valid((pid_t)id)) || process_starttime((pid_t)id,&born)) ambiguous=1;
            else if(kind==1) { plain=(pid_t)id; plain_start=born; }
            else { managed=(pid_t)id; managed_start=born; }
        }
    }
    closedir(dir);
    if(ambiguous) return -EEXIST;
    if(plain && managed) {
        int result=dhcp_stop_own(w,managed,managed_start);
        if(result) return result;
        *rescan = true;
        return -EAGAIN;
    }
    pid_t selected=plain?plain:managed; uint64_t selected_start=plain?plain_start:managed_start;
    if(!selected) {
        if(!allow_spawn) return -ESRCH;
        int result=dhcp_spawn_owner(w);
        if(result) return result;
        *rescan = true;
        return -EAGAIN;
    }
    uint64_t after;
    int fd=(int)syscall(SYS_pidfd_open,selected,0);
    if(fd<0) return -errno; /* Fail closed if pidfd is not supported. */
    if(process_starttime(selected,&after) || selected_start!=after) { close(fd); return -ESRCH; }
    *pid=selected; *start=after; return fd;
}
static int dhcp_select(Worker *w, pid_t *pid, uint64_t *start, int allow_spawn)
{
    /* One spawn and at most one hand-back to the original owner. */
    for (unsigned pass = 0; pass < 3; ++pass) {
        bool rescan = false;
        int result = dhcp_probe(w, pid, start, allow_spawn && !pass, &rescan);
        if (!rescan) return result;
    }
    return -EAGAIN;
}
static int runtime_directory(void) {
    if(mkdir(net.run_dir,0700) && errno!=EEXIST) return -errno;
    int fd=open(net.run_dir,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0) return -errno;
    struct stat st;
    if(fstat(fd,&st) || st.st_uid!=geteuid() || (st.st_mode&077)) { close(fd); return -EPERM; }
    return fd;
}
static void dhcp_names(char *request, size_t rsize, char *ack, size_t asize) {
    snprintf(request,rsize,"dhcp-%s.request",net.interface);
    snprintf(ack,asize,"dhcp-%s.ack",net.interface);
}
static void dhcp_clear(Worker *w) {
    if(!w->dhcp_nonce[0]) { w->dhcp_pid=0; w->dhcp_start=0; return; }
    int dir=runtime_directory();
    if(dir>=0) {
        char request[64],ack[64]; dhcp_names(request,sizeof(request),ack,sizeof(ack));
        unlinkat(dir,request,0); unlinkat(dir,ack,0); close(dir);
    }
    w->dhcp_nonce[0]=0;
    w->dhcp_pid=0; w->dhcp_start=0;
}
static int dhcp_begin(Worker *w) {
    int pidfd=dhcp_select(w,&w->dhcp_pid,&w->dhcp_start,1);
    if(pidfd<0) return pidfd;
    uint32_t nonce[4];
    for (size_t i = 0; i < sizeof nonce / sizeof nonce[0]; ++i)
        nonce[i] = xiaotai_random();
    hex_encode((const unsigned char *)nonce, sizeof nonce, w->dhcp_nonce);
    int dir=runtime_directory(); if(dir<0) { close(pidfd); return dir; }
    char request[64],ack[64],temp[128],body[128];
    dhcp_names(request,sizeof(request),ack,sizeof(ack));
    snprintf(temp,sizeof(temp),".%s.%s",request,w->dhcp_nonce);
    int fd=openat(dir,temp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    int result=-EIO;
    if(fd>=0) {
        struct timespec now;
        long ticks=sysconf(_SC_CLK_TCK);
        if(ticks<=0 || clock_gettime(CLOCK_BOOTTIME,&now)) { close(fd); unlinkat(dir,temp,0); close(dir); close(pidfd); return -EIO; }
        uint64_t earliest=(uint64_t)now.tv_sec*(uint64_t)ticks+
            (uint64_t)now.tv_nsec*(uint64_t)ticks/1000000000u+1;
        int n=snprintf(body,sizeof(body),"%s %" PRIu64 " %ld %" PRIu64 "\n",w->dhcp_nonce,earliest,(long)w->dhcp_pid,w->dhcp_start);
        if(write(fd,body,(size_t)n)==n && !fsync(fd) && !renameat(dir,temp,dir,request)) result=0;
        close(fd); unlinkat(dir,temp,0);
        /* A script forked before this request must never label an old lease
         * with our new nonce. Wait at most one scheduler clock tick. */
        if(!result) {
            do {
                struct timespec pause={0,1000000L}; nanosleep(&pause,NULL);
                if(clock_gettime(CLOCK_BOOTTIME,&now)) { result=-EIO; break; }
            } while((uint64_t)now.tv_sec*(uint64_t)ticks+
                (uint64_t)now.tv_nsec*(uint64_t)ticks/1000000000u<earliest);
        }
    }
    unlinkat(dir,ack,0); close(dir);
    if(!result && syscall(SYS_pidfd_send_signal,pidfd,SIGUSR1,NULL,0)<0) result=-errno;
    close(pidfd);
    return result;
}
static int dhcp_acknowledged(Worker *w, const char *ip) {
    int dir=runtime_directory(); if(dir<0) return 0;
    char request[64],ack[64],text[128],nonce[40],address[32],extra; long pid; uint64_t start,current;
    dhcp_names(request,sizeof(request),ack,sizeof(ack));
    int fd=openat(dir,ack,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC); close(dir);
    if(fd<0) return 0;
    struct stat st; ssize_t n=fstat(fd,&st)?-1:read(fd,text,sizeof(text)-1); close(fd);
    if(n<=0 || !S_ISREG(st.st_mode) || st.st_uid!=geteuid() || (st.st_mode&077)) return 0;
    text[n]=0;
    return sscanf(text,"%39s %31s %ld %" SCNu64 " %c",nonce,address,&pid,&start,&extra)==4 &&
           !strcmp(nonce,w->dhcp_nonce) && !strcmp(address,ip) && pid==w->dhcp_pid &&
           start==w->dhcp_start && !process_starttime(w->dhcp_pid,&current) && current==start;
}
/* SAVE_CONFIG in the shipped supplicant 2.6 uses fopen(config.tmp, "w") and
 * rename: the daemon's umask, not this process's, controls credential exposure.
 * Fail closed when its identity, mask or file layout cannot be verified. */
static int supplicant_arguments(const char *bytes, size_t length, const char *interface,
                                char config[PATH_MAX]) {
    if (!length || bytes[length-1] || strnlen(bytes,length)==length) return 0;
    const char *base=strrchr(bytes,'/'); base=base?base+1:bytes;
    if (strcmp(base,"wpa_supplicant")) return 0;
    const char *p=bytes+strlen(bytes)+1, *end=bytes+length;
    int interfaces=0, configurations=0, matches=0;
    config[0]=0;
    while(p<end) {
        size_t n=strnlen(p,(size_t)(end-p)); if(p+n==end) return 0;
        if(!strcmp(p,"-N")) return 0; /* Multi-interface argv needs a different resolver. */
        if(!strncmp(p,"-i",2) || !strncmp(p,"-c",2)) {
            char option=p[1]; const char *value=p+2;
            if(!*value) {
                p+=n+1; if(p>=end) return 0;
                n=strnlen(p,(size_t)(end-p)); if(p+n==end) return 0;
                value=p;
            }
            if(option=='i') { ++interfaces; matches=!strcmp(value,interface); }
            else {
                ++configurations;
                if(*value!='/' || strlen(value)>=PATH_MAX) return 0;
                copy_text(config,PATH_MAX,value);
            }
        }
        p+=n+1;
    }
    return interfaces==1 && matches && configurations==1;
}
static int private_umask(const char *status) {
    for(const char *line=status; line && *line; ) {
        if(!strncmp(line,"Umask:",6)) {
            char *end; errno=0; unsigned long mask=strtoul(line+6,&end,8);
            while(*end==' ' || *end=='\t') ++end;
            return !errno && end!=line+6 && (!*end || *end=='\n') &&
                   mask<=0777 && (mask&077)==077;
        }
        line=strchr(line,'\n'); if(line) ++line;
    }
    return 0;
}
static int private_config_file(const char *path, int missing_ok) {
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    if(fd<0) return missing_ok && errno==ENOENT;
    struct stat st;
    int safe=!fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_uid==geteuid() &&
             st.st_nlink==1 && !(st.st_mode&077);
    close(fd); return safe;
}
static int supplicant_safe_to_save(void) {
    DIR *dir=opendir("/proc"); if(!dir) return 0;
    struct dirent *entry; unsigned matched=0,safe=0;
    while((entry=readdir(dir))) {
        int id; if(number(entry->d_name,&id) || id<=1) continue;
        char path[64],args[8192],config[PATH_MAX],temporary[PATH_MAX+5];
        snprintf(path,sizeof(path),"/proc/%d",id);
        int process=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC); if(process<0) continue;
        struct stat st;
        if(fstat(process,&st) || st.st_uid!=geteuid()) { close(process); continue; }
        int fd=openat(process,"cmdline",O_RDONLY|O_CLOEXEC);
        ssize_t n=fd<0?-1:read(fd,args,sizeof(args)); if(fd>=0) close(fd);
        if(n<=0 || !supplicant_arguments(args,(size_t)n,net.interface,config)) { close(process); continue; }
        ++matched;
        fd=openat(process,"status",O_RDONLY|O_CLOEXEC);
        n=fd<0?-1:read(fd,args,sizeof(args)-1); if(fd>=0) close(fd);
        close(process);
        if(n<=0) continue;
        args[n]=0;
        if(!private_umask(args) || !private_config_file(config,0)) continue;
        snprintf(temporary,sizeof(temporary),"%s.tmp",config);
        if(private_config_file(temporary,1)) ++safe;
    }
    closedir(dir); return matched==1 && safe==1;
}
/* Keep id_str compatible with stored supplicant entries across upgrades. */
static void profile_tag(const char *name, XtWifiSecurity security, char out[96]) {
    char ssid[65];hex_encode((const unsigned char *)name,strlen(name),ssid);
    snprintf(out,96,"\"luckfox-app-%d-%s\"",security,ssid);
}
static int get_profile_tag(Worker *w, int id, char value[128]) {
    char query[64];
    snprintf(query,sizeof(query),"GET_NETWORK %d id_str",id);
    int rc=command(w,query,value,128,0);
    if (!rc) value[strcspn(value,"\r\n")]=0;
    return rc;
}
/* Reconcile only exact application-owned id_str tags after durable success.
 * Include disabled and previously orphaned profiles, which SELECT_NETWORK or
 * an interrupted rollback can leave outside the enabled/rollback list. */
static void prune_saved_profiles(Worker *w) {
    char rows[8192];
    if (command(w,"LIST_NETWORKS",rows,sizeof(rows),0)) return;
    char *lines, *line=strtok_r(rows,"\n",&lines);
    if (!line || strncmp(line,"network id",10)) return;
    while (w->command>=0 && (line=strtok_r(NULL,"\n",&lines))) {
        char *rest=line, *id_field=strsep(&rest,"\t"), *ssid_field=strsep(&rest,"\t"), ssid[33];
        int id;
        if (!rest || number(id_field,&id) || (w->active && id==w->candidate) || decode_ssid(ssid_field,ssid)) continue;
        char value[128];
        if (get_profile_tag(w,id,value)) break;
        if (strncmp(value,"\"luckfox-app-",sizeof("\"luckfox-app-")-1)) continue;
        for (int n=XT_WIFI_OPEN;n<=XT_WIFI_WPA2_PSK;++n) {
            XtWifiSecurity security=(XtWifiSecurity)n;
            char tag[96];profile_tag(ssid,security,tag);
            if (strcmp(value,tag)) continue;
            int duplicate=security==w->target.security && !strcmp(ssid,w->target.ssid);
            if (!duplicate && (known_count<WIFI_HISTORY_LIMIT || saved_index(ssid,security)>=0)) break;
            if (!network_command(w,"REMOVE_NETWORK",id,0))
                for (unsigned i=0;i<w->enabled_count;++i)
                    if (w->enabled[i]==id) w->enabled[i]=-1;
            break;
        }
    }
}
static void refresh_forget_cache(Worker *w) {
    int present=profile_has_forget_markers();
    if(present>=0)w->have_markers=present;
    w->marker_ssid[0]=0;
}
static int forgotten_current(Worker *w,const char *ssid,XtWifiSecurity security) {
    if(!w->have_markers || !ssid[0] || security==XT_WIFI_UNSUPPORTED)return 0;
    if(strcmp(w->marker_ssid,ssid) || w->marker_security!=security) {
        int blocked=profile_forgotten(ssid,security);
        if(blocked<0)return 0; /* A storage error cannot prove a network was forgotten. */
        copy_text(w->marker_ssid,sizeof(w->marker_ssid),ssid);
        w->marker_security=security; w->marker_value=blocked;
    }
    return w->marker_value;
}
enum { CONFIG_OTHER, CONFIG_OWNED, CONFIG_OEM, CONFIG_UNCERTAIN };
/* Prove an OEM config's *exclusive* security before disabling it. Mixed
 * WPA/RSN profiles and key_mgmt=NONE (which may also be WEP) stay intact. */
static int forget_config_kind(Worker *w,int id,const char *ssid,XtWifiSecurity security) {
    char tag[96],value[128],query[64];
    profile_tag(ssid,security,tag);
    if(get_profile_tag(w,id,value))return -EIO;
    if(!strcmp(value,tag))return CONFIG_OWNED;
    if(!strncmp(value,"\"luckfox-app-",sizeof("\"luckfox-app-")-1))return CONFIG_OTHER;
    snprintf(query,sizeof(query),"GET_NETWORK %d key_mgmt",id);
    if(command(w,query,value,sizeof(value),0))return -EIO;
    value[strcspn(value,"\r\n")]=0;
    if(!strcmp(value,"FAIL"))return CONFIG_UNCERTAIN;
    if(security==XT_WIFI_OPEN)return strstr(value,"NONE")?CONFIG_UNCERTAIN:CONFIG_OTHER;
    if(!strstr(value,"PSK"))return CONFIG_OTHER;
    if(strcmp(value,"WPA-PSK"))return CONFIG_UNCERTAIN;
    snprintf(query,sizeof(query),"GET_NETWORK %d proto",id);
    if(command(w,query,value,sizeof(value),0))return -EIO;
    value[strcspn(value,"\r\n")]=0;
    const char *protocol=security==XT_WIFI_WPA2_PSK?"RSN":"WPA";
    if(!strcmp(value,protocol))return CONFIG_OEM;
    return strstr(value,protocol) || !strcmp(value,"FAIL")?CONFIG_UNCERTAIN:CONFIG_OTHER;
}
static int forgotten_config(Worker *w,int id,const char *ssid) {
    if(!w->have_markers)return CONFIG_OTHER;
    int result=CONFIG_OTHER;
    for(int n=XT_WIFI_OPEN;n<=XT_WIFI_WPA2_PSK;++n) {
        int stored=profile_forgotten(ssid,(XtWifiSecurity)n);
        if(stored<0)return stored;
        if(!stored)continue;
        int kind=forget_config_kind(w,id,ssid,(XtWifiSecurity)n);
        if(kind<0 || kind==CONFIG_OWNED || kind==CONFIG_OEM)return kind;
        if(kind==CONFIG_UNCERTAIN)result=kind;
    }
    return result;
}
static int forget_runtime_check(Worker *w,const char *ssid,XtWifiSecurity security,int allow_current);
/* only==NULL is startup reconciliation; leave the current link for STATUS
 * verification and leave the user's in-flight fresh credential alone. */
static int reconcile_forgotten(Worker *w,const char *only,XtWifiSecurity security,
                               int allow_current,int *external_copy) {
    char rows[8192];
    if(command(w,"LIST_NETWORKS",rows,sizeof(rows),0))return -EIO;
    char *save,*line=strtok_r(rows,"\n",&save);
    if(!line || strncmp(line,"network id",10))return -EIO;
    while((line=strtok_r(NULL,"\n",&save))) {
        char *field=line,*id_text=strsep(&field,"\t"),*label=strsep(&field,"\t"),ssid[33];
        int id;
        if(!field || !label || number(id_text,&id) || decode_ssid(label,ssid))continue;
        if((w->active && id==w->candidate) || (only?strcmp(only,ssid):strstr(field,"[CURRENT]")!=NULL))continue;
        int kind=only?forget_config_kind(w,id,ssid,security):forgotten_config(w,id,ssid);
        if(kind<0)return kind;
        if(kind==CONFIG_OTHER)continue;
        if(kind!=CONFIG_OWNED && external_copy)*external_copy=1;
        if(kind==CONFIG_UNCERTAIN || (kind==CONFIG_OEM && strstr(field,"[DISABLED]")))continue;
        if(only) {
            int check=forget_runtime_check(w,ssid,security,allow_current);
            if(check)return check;
        }
        if(network_command(w,kind==CONFIG_OWNED?"REMOVE_NETWORK":"DISABLE_NETWORK",id,0))return -EIO;
    }
    return 0;
}
/* SELECT_NETWORK disables all other ids. An individual FAIL must not
 * strand the remaining networks. Transport errors invalidate w->command. */
static void restore_enabled(Worker *w, int shutdown)
{
    int64_t until = monotonic_ms() + 1000;
    for (unsigned i = 0; i < w->enabled_count && w->command >= 0 && monotonic_ms() < until; ++i) {
        if (w->enabled[i] >= 0) (void)network_command(w, "ENABLE_NETWORK", w->enabled[i], shutdown);
    }
}

/* A failed remove may leave a profile in the supplicant. It must no
 * longer be exempt from later pruning or block a saved reconnection. */
static void retire_candidate(Worker *w, int shutdown)
{
    if (w->candidate >= 0 && w->command >= 0 &&
        network_command(w, "REMOVE_NETWORK", w->candidate, shutdown) && w->command >= 0)
        (void)network_command(w, "DISABLE_NETWORK", w->candidate, shutdown);
    w->candidate = -1;
}

static int persist(Worker *w) {
    /* The OEM may overwrite the system configuration at boot. Persist the
     * validated app credentials first; never prune profiles on a failed save. */
    int result=save_profile(&w->target);
    if(w->have_markers)refresh_forget_cache(w);
    if (!result && reload_saved(&w->target)>0) prune_saved_profiles(w);
    restore_enabled(w, 0);
    if (result) return result;
    if(!supplicant_safe_to_save()) return 0;
    char reply[128];
    int queried=!command(w,"GET update_config",reply,sizeof(reply),0);
    int disabled=queried && (!strcmp(reply,"0\n") || !strcmp(reply,"0"));
    /* UNKNOWN COMMAND from old GET implementations is supported; SAVE_CONFIG
     * still enforces update_config. Never enable it or change daemon umask. */
    if(!disabled && w->command>=0) (void)ok(w,"SAVE_CONFIG",0);
    return 0;
}
static void unavailable(void) {
    pthread_mutex_lock(&net.lock);
    net.snapshot.has_ip=net.snapshot.saved=0; net.snapshot.ipv4[0]=net.snapshot.current_ssid[0]=0;
    net.snapshot.state=XT_NETWORK_DISCONNECTED; net.snapshot.current_security=XT_WIFI_UNSUPPORTED;
    ++net.snapshot.generation;
    pthread_mutex_unlock(&net.lock);
}
static void rollback_failed(Worker *w) {
    retire_candidate(w, 0);
    restore_enabled(w, 0);
    w->active=0; w->rollback_pending=4; w->associated=w->link_interrupted=0;
    w->lease_retry_at=monotonic_ms()+SAVED_RETRY_MS;
    erase(&w->target,sizeof(w->target)); dhcp_clear(w);
    if (!w->profile_join) publish_connection(NULL,XT_WIFI_UNSUPPORTED,NULL,NULL);
    unavailable();
    if(!w->manual_pending) { w->reapply_inflight=0; auto_indicator(0); }
    if (w->previous>=0) publish("Previous network recovery failed", "Unable to restore the previous network; select a Wi-Fi network to retry");
    else publish("Disconnected",NULL); /* Keep the original candidate error. */
}
static void rollback_retry(Worker *w) {
    dhcp_clear(w);
    if(w->rollback_attempts>=2 || monotonic_ms()>=w->rollback_limit) { rollback_failed(w); return; }
    w->rollback_pending=1; w->rollback_retry_at=monotonic_ms()+500;
    publish("Retrying previous network recovery",NULL);
}
/* Shutdown need not wait for a fresh lease. An explicit disconnect must
 * restore the enabled set without asking the supplicant to reconnect. */
static void end_attempt(Worker *w, bool shutdown)
{
    if (!w->active) return;
    retire_candidate(w, shutdown);
    if (shutdown && w->previous >= 0 && w->rollback_pending < 2 && w->command >= 0)
        (void)network_command(w, "SELECT_NETWORK", w->previous, 1);
    restore_enabled(w, shutdown);
    w->active = w->rollback_pending = w->associated = 0;
    dhcp_clear(w);
    erase(&w->target, sizeof w->target);
}

static void rollback(Worker *w)
{
    if (!w->rollback_pending) {
        w->lease_release_pending = w->lease_release_sent = 0;
        w->candidate_release_at = 0;
        w->rollback_pending = 1;
        w->rollback_attempts = 0;
        w->rollback_limit = monotonic_ms() + (int64_t)net.timeout_ms * 2 + 1000;
        w->rollback_retry_at = 0;
        dhcp_clear(w);
        if (w->previous >= 0)
            publish_connection(w->previous_ssid, w->previous_security, "Restoring previous network", NULL);
        else
            publish("Removing candidate network", NULL);
        unavailable();
    }
    if (w->rollback_pending != 1) return;
    if (monotonic_ms() >= w->rollback_limit) { rollback_failed(w); return; }
    if (w->command < 0 || monotonic_ms() < w->rollback_retry_at) return;
    ++w->rollback_attempts;
    if (w->candidate >= 0) {
        if (network_command(w, "REMOVE_NETWORK", w->candidate, 0)) { rollback_retry(w); return; }
        w->candidate = -1;
    }
    if (w->previous < 0) { rollback_failed(w); return; }
    if (network_command(w, "SELECT_NETWORK", w->previous, 0)) { rollback_retry(w); return; }
    /* A SELECT acknowledgement is not association or DHCP completion. */
    w->rollback_pending = 2;
    w->rollback_deadline = monotonic_ms() + net.timeout_ms;
    w->poll_at = 0;
    publish("Restoring previous network", NULL);
}
static void fail_connect(Worker *w, const char *error, int wrong_key) {
    pthread_mutex_lock(&net.lock);
    if (wrong_key && !w->reapply_inflight && !++net.snapshot.manual_wrong_key_generation)
        ++net.snapshot.manual_wrong_key_generation;
    if (w->profile_join && !w->profile_error)
        w->profile_error = wrong_key ? -EKEYREJECTED : -EIO;
    publish_locked(NULL, error);
    pthread_mutex_unlock(&net.lock);
    rollback(w);
}
static int remember_networks(Worker *w) {
    char reply[8192];
    if (command(w, "LIST_NETWORKS", reply, sizeof(reply), 0)) return -EIO;
    w->enabled_count = 0; w->previous = -1;
    char target_tag[96]="";
    if (saved_index(w->target.ssid,w->target.security)>=0)
        profile_tag(w->target.ssid,w->target.security,target_tag);
    char *save, *line = strtok_r(reply, "\n", &save);
    if(!line || strncmp(line,"network id",10)) return -EIO;
    while ((line = strtok_r(NULL, "\n", &save))) {
        char *tab = strchr(line, '\t'); int id;
        if (!tab) continue;
        *tab = 0;
        if (number(line, &id)) continue;
        char *state = strrchr(tab + 1, '\t');
        if (!state) continue;
        if (strstr(state, "[CURRENT]")) w->previous = id;
        if (!strstr(state, "[DISABLED]")) {
            if (w->enabled_count == MAX_OLD_NETWORKS) return -E2BIG;
            unsigned pos=w->enabled_count;
            w->enabled_is_saved_target[pos]=0;
            char *ssid_field=tab+1, *end=strchr(ssid_field,'\t'), ssid[33];
            if ((target_tag[0] || w->have_markers) && end) {
                *end=0;
                if(decode_ssid(ssid_field,ssid))continue;
                int kind=forgotten_config(w,id,ssid);
                if(kind<0)return kind;
                if(kind==CONFIG_OWNED || kind==CONFIG_OEM)continue;
                if (target_tag[0] && !strcmp(ssid,w->target.ssid)) {
                    char value[128];
                    if (get_profile_tag(w,id,value)) return -EIO;
                    w->enabled_is_saved_target[pos]=!strcmp(value,target_tag);
                }
            }
            w->enabled[w->enabled_count++] = id;
        }
    }
    /* Only a genuinely associated network is a known rollback destination. */
    int completed=0,previous=-1;
    if(command(w,"STATUS",reply,sizeof(reply),0)) return -EIO;
    XtWifiSecurity previous_security=associated_security(reply);
    w->previous_security = previous_security;
    parse_status(reply,&previous,&completed,w->previous_ssid);
    w->previous=completed && !forgotten_current(w,w->previous_ssid,previous_security)?previous:-1;
    return 0;
}
/* SELECT_NETWORK disabled the old entries. If the stored key itself failed,
 * keep only its exact application-owned entries out of this rollback. */
static void exclude_rejected_profiles(Worker *w) {
    unsigned remaining=0;
    for (unsigned i=0;i<w->enabled_count;++i) {
        if (w->enabled_is_saved_target[i]) {
            if (w->enabled[i]==w->previous) w->previous=-1;
        } else w->enabled[remaining++]=w->enabled[i];
    }
    w->enabled_count=remaining;
}
static void startup_lease_clear(Worker *w) {
    int pending=w->startup_lease_pending;
    if(pending || w->startup_lease_failed)dhcp_clear(w);
    w->startup_lease_pending=w->startup_lease_failed=0;
    w->lease_release_pending=w->lease_release_sent=0; w->candidate_release_at=0;
    w->startup_ssid[0]=0;
    if(pending){publish_connection(NULL,XT_WIFI_UNSUPPORTED,NULL,NULL);auto_indicator(0);}
}
static int connect_network(Worker *w, const XtWifiConnectRequest *r) {
    if (w->active) { publish(NULL, "A connection attempt is already running"); return -EBUSY; }
    startup_lease_clear(w);
    w->target = *r;
    if (make_psk(&w->target)) { erase(&w->target, sizeof(w->target)); publish(NULL, "Unable to prepare Wi-Fi credentials"); return -EIO; }
    if (remember_networks(w)) { erase(&w->target, sizeof(w->target)); publish(NULL, "Unable to read existing networks"); return -EIO; }
    char reply[128], request[192], ssid[65];
    if (command(w, "ADD_NETWORK", reply, sizeof(reply), 0) || number(reply, &w->candidate)) {
        erase(&w->target, sizeof(w->target)); publish(NULL, "Unable to create Wi-Fi network"); return -EIO;
    }
    w->rollback_pending=0; w->rollback_attempts=0; dhcp_clear(w);
    w->active = 1; w->associated = 0; w->dhcp_attempts=0; w->dhcp_retry_at=0;
    w->connect_deadline = monotonic_ms() + net.timeout_ms;
    w->poll_at = 0;
    publish_connection(r->ssid,r->security,"Connecting","");
    hex_encode((const unsigned char *)r->ssid, strlen(r->ssid), ssid);
    snprintf(request, sizeof(request), "SET_NETWORK %d ssid %s", w->candidate, ssid);
    int result = ok(w, request, 0);
    snprintf(request, sizeof(request), "SET_NETWORK %d scan_ssid %d", w->candidate, r->hidden);
    if (!result) result = ok(w, request, 0);
    snprintf(request, sizeof(request), "SET_NETWORK %d key_mgmt %s", w->candidate,
             r->security == XT_WIFI_OPEN ? "NONE" : "WPA-PSK");
    if (!result) result = ok(w, request, 0);
    if (!result && r->security!=XT_WIFI_OPEN) {
        snprintf(request,sizeof(request),"SET_NETWORK %d proto %s",w->candidate,
                 r->security==XT_WIFI_WPA2_PSK?"RSN":"WPA");
        result=ok(w,request,0);
    }
    if (r->security != XT_WIFI_OPEN) {
        snprintf(request, sizeof(request), "SET_NETWORK %d psk %s", w->candidate, w->target.password);
        if (!result) result = ok(w, request, 0);
        erase(request, sizeof(request));
    }
    if (!result) {
        char tag[96];profile_tag(r->ssid,r->security,tag);
        snprintf(request,sizeof(request),"SET_NETWORK %d id_str %s",w->candidate,tag);
        result=ok(w,request,0);
    }
    if (!result) result = network_command(w, "SELECT_NETWORK", w->candidate, 0);
    if (result) fail_connect(w, "Wi-Fi configuration failed; restoring previous network", 0);
    return result;
}
static void scan_networks(Worker *w, int manual) {
    if (w->active && (!w->reapply_inflight || w->manual_pending)) {
        publish(NULL, "Wait for the connection attempt to finish");
        finish_scan(w, -EBUSY);
        return;
    }
    if (w->scan_deadline) return;
    w->next_saved_scan=monotonic_ms()+SAVED_SCAN_INTERVAL_MS;
    char reply[64];
    if (command(w,"SCAN",reply,sizeof(reply),0) ||
        (strcmp(reply,"OK\n") && strcmp(reply,"FAIL-BUSY\n"))) {
        publish(NULL, "Wi-Fi scan could not be started"); finish_scan(w, -EIO); return;
    }
    w->scan_deadline = monotonic_ms() + SCAN_TIMEOUT_MS;
    set_scanning(1); publish("Scanning", manual ? "" : NULL);
}
/* The OEM network monitor can kill/restart all udhcpc instances, and its
 * foreground client backgrounds after its first lease. Re-select a fresh
 * owner and nonce while staying within the connection's overall deadline. */
static int dhcp_ensure_request(Worker *w) {
    uint64_t current;
    if(w->dhcp_pid>0 && !process_starttime(w->dhcp_pid,&current) && current==w->dhcp_start) return 0;
    if(monotonic_ms()<w->dhcp_retry_at) return 1;
    if(w->dhcp_attempts>=DHCP_MAX_RECOVERIES) return -ETIMEDOUT;
    ++w->dhcp_attempts;
    dhcp_clear(w);
    int result=dhcp_begin(w);
    if(!result) return 0;
    dhcp_clear(w);
    if(result==-ENOSYS || result==-EPERM || result==-EINVAL || result==-EACCES) return result;
    /* Briefly overlapping old/new PIDs can be an OEM daemonization, but never
     * signal an ambiguous client; persistent ambiguity ends in a bounded error. */
    if(result==-EEXIST && w->dhcp_attempts>=3) return result;
    w->dhcp_retry_at=monotonic_ms()+500;
    return 1;
}
/* A surviving supplicant and DHCP owner may still hold another AP's address
 * after an application restart. Keep the association, but adopt its IPv4 only
 * after this worker's fresh nonce/PID/start-time handshake. This is not a new
 * candidate: failure must never REMOVE_NETWORK on an existing configuration. */
static void startup_lease_begin(Worker *w, int id, const char *ssid, XtWifiSecurity security, const char *old_ip) {
    if(!(w->lease_release_pending && w->lease_release_sent)) {
        dhcp_clear(w); copy_text(w->release_ip,sizeof(w->release_ip),old_ip);
        w->lease_release_pending=w->release_ip[0] && !(atomic_load(&net.runtime_hint)&XT_WIFI_HOLD_LINK);
        w->lease_release_sent=0;
    }
    w->dhcp_attempts=0;w->dhcp_retry_at=0;
    w->startup_lease_pending=1;w->startup_lease_failed=0;
    w->startup_network_id=id;
    copy_text(w->startup_ssid,sizeof(w->startup_ssid),ssid);
    w->startup_lease_deadline=monotonic_ms()+net.timeout_ms;
    auto_indicator(1);
    publish_connection(ssid,security,"Connected to Wi-Fi; waiting for an IP address","");
}
/* Owner selection can block while the OEM replaces its DHCP process. Check
 * the candidate association and address again before releasing anything. */
static int association_still_has_old_ip(Worker *w) {
    char reply[4096],ssid[33],ip[16]; int id,completed;
    if(command(w,"STATUS",reply,sizeof(reply),0))return 0;
    parse_status(reply,&id,&completed,ssid);
    struct pollfd notice={w->events,POLLIN,0};
    return completed && id==(w->active?w->candidate:w->startup_network_id) &&
        !strcmp(ssid,w->active?w->target.ssid:w->startup_ssid) &&
        get_ipv4(ip) && !strcmp(ip,w->release_ip) && poll(&notice,1,0)==0;
}
/* Wait only for the address we decided to release. A different kernel
 * address still needs a matching fresh DHCP acknowledgement. */
static int lease_request(Worker *w, int stale_ip_present) {
    if(w->lease_release_pending) {
        if(!w->lease_release_sent) {
            if(stale_ip_present) {
                /* BusyBox USR1 first unicasts to its old DHCP server and can
                 * keep another AP's address for 30 seconds. Release through
                 * the verified owner; never clear interfaces from the app. */
                if(w->active && monotonic_ms()<w->dhcp_retry_at)return 1;
                int fd=dhcp_select(w,&w->dhcp_pid,&w->dhcp_start,1);
                if(fd==-EEXIST && w->active && ++w->dhcp_attempts<3) {
                    w->dhcp_retry_at=monotonic_ms()+500;
                    return 1;
                }
                if(fd<0)return fd==-ESRCH || fd==-ECHILD || fd==-EAGAIN?1:fd;
                if(!association_still_has_old_ip(w)) { close(fd); return 1; }
                pthread_mutex_lock(&net.lock);
                int hold=!w->active && (atomic_load(&net.runtime_hint)&XT_WIFI_HOLD_LINK);
                int defer=hold || net.count || atomic_load(&net.stop) || atomic_load(&net.deliberate_disconnect) ||
                    monotonic_ms()>=(w->active?w->connect_deadline:w->startup_lease_deadline);
                int result=0;
                if(!defer && syscall(SYS_pidfd_send_signal,fd,SIGUSR2,NULL,0)<0)result=-errno;
                pthread_mutex_unlock(&net.lock);
                close(fd);
                if(hold){dhcp_clear(w);w->lease_release_pending=0;}
                if(defer)return 1;
                if(result)return result==-ESRCH?1:result;
                w->lease_release_sent=1;
                return 1;
            }
        } else {
            uint64_t current;
            if(process_starttime(w->dhcp_pid,&current) || current!=w->dhcp_start) {
                /* A replacement owner can start with the old address still
                 * installed. Re-select and release that owner, never the PID
                 * of the vanished process. The overall deadline is unchanged. */
                dhcp_clear(w);w->lease_release_sent=0;
                return 1;
            }
            if(stale_ip_present)return 1;
        }
        /* Observing deconfiguration separates USR2 from USR1; standard signal
         * delivery order alone does not guarantee a release followed by renew. */
        dhcp_clear(w);w->lease_release_pending=0;
    }
    return dhcp_ensure_request(w);
}
static void startup_lease_failed(Worker *w) {
    dhcp_clear(w);
    w->startup_lease_pending=0;w->startup_lease_failed=1;w->link_interrupted=0;
    w->lease_retry_at=monotonic_ms()+SAVED_RETRY_MS;
    publish_connection(NULL,XT_WIFI_UNSUPPORTED,NULL,NULL);auto_indicator(0);
    publish("Waiting for an IP address","Unable to confirm a fresh IP lease; select a network to retry");
}
/* DHCP hooks bind an owner and nonce, but cannot see which AP is associated.
 * Invalidate a request spanning a disconnect, including a brief event pair
 * between STATUS polls. The surrounding operation keeps its original timeout. */
static void interrupt_lease(Worker *w) {
    w->link_interrupted=1; w->associated=0; w->candidate_release_at=0;
    if(w->rollback_pending==3)w->rollback_pending=2;
    /* A release already sent must finish before the next renew signal. */
    if(w->lease_release_pending && w->lease_release_sent)return;
    dhcp_clear(w); w->lease_release_pending=w->lease_release_sent=0;
    w->dhcp_attempts=0; w->dhcp_retry_at=0;
}
static int forget_status(Worker *w,const char *ssid,XtWifiSecurity security) {
    char reply[4096],current[33]; int id,completed;
    if(command(w,"STATUS",reply,sizeof(reply),0) || !strstr(reply,"wpa_state="))return -EIO;
    XtWifiSecurity mode=associated_security(reply);
    parse_status(reply,&id,&completed,current);
    return completed && id>=0 && mode==security && !strcmp(ssid,current);
}
static int forget_runtime_check(Worker *w,const char *ssid,XtWifiSecurity security,int allow_current) {
    if(w->active || w->manual_pending || w->startup_lease_pending ||
            (w->rollback_pending && w->rollback_pending!=4))return -EBUSY;
    int current=forget_status(w,ssid,security);
    if(current<=0)return current;
    if(!allow_current)return -ESTALE;
    return (atomic_load(&net.runtime_hint)&XT_WIFI_HOLD_LINK)?-EBUSY:0;
}
static int disconnect_forgotten(Worker *w,const char *ssid,XtWifiSecurity security,int allow_current) {
    int current=forget_status(w,ssid,security);
    if(current<=0)return current;
    if(!allow_current)return -ESTALE;
    if(atomic_load(&net.runtime_hint)&XT_WIFI_HOLD_LINK)return -EBUSY;
    if(ok(w,"DISCONNECT",0))return -EIO;
    startup_lease_clear(w); interrupt_lease(w); unavailable();
    w->rollback_pending=0;w->reapply_done=1;w->scan_ready=0;w->next_saved_scan=0;w->poll_at=0;
    return 0;
}
static int forget_runtime_cleanup(Worker *w,const char *ssid,XtWifiSecurity security,int allow_current,int *keep_marker) {
    *keep_marker=1;
    int rc=forget_runtime_check(w,ssid,security,allow_current);
    if(rc)return rc;
    if((rc=disconnect_forgotten(w,ssid,security,allow_current)))return rc;
    int external=0;
    if((rc=reconcile_forgotten(w,ssid,security,allow_current,&external)))return rc;
    /* Only a successful private SAVE_CONFIG proves stale app-owned rows have
     * been removed from the daemon's on-disk copy. Otherwise keep the marker. */
    if(supplicant_safe_to_save()) {
        char reply[64];
        if(!command(w,"GET update_config",reply,sizeof(reply),0) && strcmp(reply,"0\n") && strcmp(reply,"0") &&
                !ok(w,"SAVE_CONFIG",0)) *keep_marker=external;
    }
    return 0;
}
static void update_status(Worker *w) {
    char reply[4096], ssid[33], ip[16]; int id, completed;
    if (command(w, "STATUS", reply, sizeof(reply), 0)) return;
    /* A queued departure can invalidate the snapshot/ACK we just obtained. */
    struct pollfd notice={w->events,POLLIN,0};
    if(poll(&notice,1,0)>0 && (notice.revents&POLLIN))return;
    XtWifiSecurity current_security=associated_security(reply);
    parse_status(reply, &id, &completed, ssid);
    int has_ip = completed && get_ipv4(ip), verified=0;
    int matched_candidate=completed && id==w->candidate && !strcmp(ssid,w->target.ssid);
    int matched_previous=completed && id==w->previous && !strcmp(ssid,w->previous_ssid);
    if(completed && !matched_candidate && forgotten_current(w,ssid,current_security) && !w->active &&
            !(atomic_load(&net.runtime_hint)&XT_WIFI_HOLD_LINK)) {
        /* The OEM may reload an old config. Recheck the negotiated identity
         * before disconnecting. Allow only a user's fresh candidate through. */
        if(monotonic_ms()>=w->block_retry_at) {
            w->block_retry_at=monotonic_ms()+3000;
            int rc=disconnect_forgotten(w,ssid,current_security,1);
            if(!rc) {
                (void)reconcile_forgotten(w,ssid,current_security,1,NULL);
                return;
            }
            if(rc!=-EBUSY)publish(NULL,"Unable to disconnect ignored Wi-Fi; will retry");
        }
        /* The daemon still reports association. Do not carry a previous
         * network's verified IP or saved flag into this blocked link. */
        pthread_mutex_lock(&net.lock);
        net.snapshot.state=XT_NETWORK_CONNECTED; net.snapshot.has_ip=net.snapshot.saved=0;
        copy_text(net.snapshot.current_ssid,sizeof(net.snapshot.current_ssid),ssid);
        net.snapshot.current_security=current_security; net.snapshot.ipv4[0]=0;
        ++net.snapshot.generation; pthread_mutex_unlock(&net.lock);
        return;
    }
    if(!completed || (w->active && !w->rollback_pending && w->associated && !matched_candidate) ||
            (w->rollback_pending==3 && !matched_previous))
        interrupt_lease(w);
    int returned=completed && w->link_interrupted;
    if(completed)w->link_interrupted=0;
    int retry_due=(w->rollback_pending==4 || w->startup_lease_failed) &&
        monotonic_ms()>=w->lease_retry_at && !(atomic_load(&net.runtime_hint)&XT_WIFI_HOLD_LINK);
    /* An unsolicited switch may already have a new OEM lease. Never release
     * it; only consider the known previous network's still-installed address. */
    const char *old_ip=has_ip && !strcmp(ip,w->verified_ip) && strcmp(ssid,w->lease_ssid) ? ip : "";
    if (w->rollback_pending==4 && !w->active && completed &&
            (!matched_previous || returned || retry_due) && !w->manual_pending &&
            !atomic_load(&net.deliberate_disconnect) && saved_usable(ssid,current_security)) {
        w->rollback_pending=0;
        startup_lease_begin(w,id,ssid,current_security,!matched_previous?old_ip:"");
    }
    int adopting=w->startup_lease_pending || w->startup_lease_failed;
    int identity_changed=adopting ?
        (id!=w->startup_network_id || strcmp(ssid,w->startup_ssid)) :
        (w->lease_ssid[0] && (id!=w->lease_id || strcmp(ssid,w->lease_ssid)));
    if (w->reapply_done && completed && !w->active && !w->rollback_pending &&
        !atomic_load(&net.deliberate_disconnect) && (identity_changed ||
            (!w->startup_lease_pending && (w->lease_ssid[0] || adopting) && (returned || retry_due))))
        startup_lease_begin(w,id,ssid,current_security,identity_changed?old_ip:"");
    /* At startup keep an already-associated known SSID. Its old IP must pass
     * the existing release/nonce/ACK check before the UI advertises it. */
    if (!w->reapply_done && !w->active && !w->rollback_pending && completed) {
        if (saved_usable(ssid,current_security)) {
            w->reapply_done=1;
            startup_lease_begin(w,id,ssid,current_security,has_ip?ip:"");
        }
        if (has_ip && (atomic_load(&net.runtime_hint)&(XT_WIFI_PATH_CONFIRMED|XT_WIFI_HOLD_LINK)))
            w->reapply_done=1;
    }
    if(w->startup_lease_pending) {
        int actual_ip=has_ip;
        has_ip=0;
        if(monotonic_ms()>=w->startup_lease_deadline)startup_lease_failed(w);
        else if(completed && id==w->startup_network_id && !strcmp(ssid,w->startup_ssid)) {
            int request=lease_request(w,actual_ip && !strcmp(ip,w->release_ip));
            if(request<0)startup_lease_failed(w);
            else if(!request && actual_ip && dhcp_acknowledged(w,ip)) {
                w->startup_lease_pending=0;
                dhcp_clear(w);publish_connection(NULL,XT_WIFI_UNSUPPORTED,NULL,NULL);auto_indicator(0);
                verified=has_ip=1;publish("Connected","");
            }
        }
    }
    if(w->startup_lease_failed)has_ip=0;
    if(w->rollback_pending) {
        int actual_ip=has_ip;
        has_ip=0;
        if((w->rollback_pending==2 || w->rollback_pending==3) && matched_previous) {
            if(w->rollback_pending==2) {
                dhcp_clear(w); w->dhcp_attempts=0; w->dhcp_retry_at=0;
                w->rollback_pending=3;
                publish("Previous Wi-Fi associated; waiting for a fresh IP lease",NULL);
            } else if(w->rollback_pending==3) {
                int request=dhcp_ensure_request(w);
                if(request<0) rollback_retry(w);
                else if(!request && actual_ip && dhcp_acknowledged(w,ip)) {
                restore_enabled(w, 0);
                w->active=w->rollback_pending=w->associated=0;
                erase(&w->target,sizeof(w->target));
                dhcp_clear(w);
                if (!w->profile_join) publish_connection(NULL,XT_WIFI_UNSUPPORTED,NULL,NULL);
                if(!w->manual_pending) { w->reapply_inflight=0; auto_indicator(0); }
                verified=has_ip=1;
                publish("Previous network restored",NULL);
                }
            }
        }
    } else if(w->active && !matched_candidate) has_ip=0;
    else if (w->active && matched_candidate) {
        int retained_ip=has_ip && !strcmp(ip,w->verified_ip);
        if(!w->associated) {
            w->associated=1;
            if(retained_ip && w->previous>=0 && w->previous==w->lease_id &&
                    !strcmp(w->previous_ssid,w->lease_ssid) && strcmp(ssid,w->previous_ssid))
                w->candidate_release_at=monotonic_ms()+1200;
        }
        if(!retained_ip)w->candidate_release_at=0;
        int request=lease_request(w,retained_ip);
        if(request<0) {
            fail_connect(w,request==-ENOSYS?"DHCP safe process signals unavailable; restoring previous network":
                request==-EEXIST?"Multiple Wi-Fi DHCP clients; restoring previous network":
                "Unable to renew the existing DHCP client; restoring previous network", 0);
            return;
        }
        if(request>0) has_ip=0;
        else if(has_ip) verified=has_ip=dhcp_acknowledged(w,ip);
        /* Allow normal renew on a shared subnet first. Only abandon that
         * nonce if the prior SSID's verified address remains on the new link. */
        if(!request && !has_ip && w->candidate_release_at &&
                monotonic_ms()>=w->candidate_release_at) {
            w->candidate_release_at=0; dhcp_clear(w);
            copy_text(w->release_ip,sizeof(w->release_ip),ip);
            w->dhcp_attempts=0; w->dhcp_retry_at=0; w->lease_release_pending=1;
        }
    }
    pthread_mutex_lock(&net.lock);
    XtNetworkState state = completed && w->rollback_pending!=4 ? XT_NETWORK_CONNECTED : XT_NETWORK_DISCONNECTED;
    XtWifiSecurity active_security = state == XT_NETWORK_CONNECTED ? current_security : XT_WIFI_UNSUPPORTED;
    /* An unchanged periodic STATUS reply must not invalidate a displayed row. */
    int changed = state != net.snapshot.state || has_ip != net.snapshot.has_ip ||
        active_security != net.snapshot.current_security ||
        strcmp(net.snapshot.current_ssid, ssid) || strcmp(net.snapshot.ipv4, has_ip ? ip : "");
    net.snapshot.state = state;
    if (has_ip) {
        if(verified)copy_text(w->verified_ip,sizeof(w->verified_ip),ip);
        else if(id!=w->lease_id || strcmp(ssid,w->lease_ssid) || strcmp(ip,w->verified_ip))
            w->verified_ip[0]=0;
        copy_text(w->lease_ssid,sizeof(w->lease_ssid),ssid); w->lease_id=id;
    }
    if(!has_ip || w->active)net.snapshot.saved=0;
    else if(verified || !net.snapshot.has_ip)net.snapshot.saved=saved_usable(ssid,current_security);
    net.snapshot.has_ip = has_ip;
    net.snapshot.current_security=active_security;
    copy_text(net.snapshot.current_ssid, sizeof(net.snapshot.current_ssid), ssid);
    copy_text(net.snapshot.ipv4, sizeof(net.snapshot.ipv4), has_ip ? ip : "");
    if (changed) ++net.snapshot.generation;
    pthread_mutex_unlock(&net.lock);
    if (w->active && !w->rollback_pending && completed && id == w->candidate && !strcmp(ssid, w->target.ssid)) {
        if (has_ip) {
            int saved = !persist(w);
            w->active = 0;
            w->candidate = -1;
            w->reapply_inflight = 0;
            dhcp_clear(w);
            erase(&w->target, sizeof(w->target));
            publish("Connected", saved ? "" : "Connected, but settings could not be saved; retry before reboot");
            finish_join(w, saved ? 0 : -EIO, saved);
        } else publish("Connected to Wi-Fi; waiting for an IP address", NULL);
    } else if (!w->active && !w->rollback_pending && !w->scan_deadline &&
               !w->startup_lease_pending && !w->startup_lease_failed)
        publish(completed ? has_ip ? "Connected" : "Waiting for an IP address" : "Disconnected", NULL);
    int64_t now=monotonic_ms();
    if (w->active || w->profile_join || w->manual_pending || w->startup_lease_pending ||
        (w->rollback_pending && w->rollback_pending!=4) ||
        atomic_load(&net.deliberate_disconnect) || (atomic_load(&net.runtime_hint)&XT_WIFI_HOLD_LINK))
        return;
    pthread_mutex_lock(&net.lock);
    int manual=net.connect_reserved || net.count;
    pthread_mutex_unlock(&net.lock);
    if (manual) return;

    if (!w->reapply_done && now>=w->reapply_after) {
        /* On a cold, disconnected radio prefer a visible remembered AP. Give
         * scanning a bounded head start; hidden/legacy profiles still work. */
        if (!completed && known_count>1 && !w->startup_scan) {
            w->startup_scan=1; scan_networks(w,0); return;
        }
        if (w->startup_scan && !w->reapply_attempts && w->scan_deadline) return;
        XtWifiConnectRequest saved={0};
        int index=w->scan_ready ? visible_saved() : -1;
        int result;
        if (index>=0) result=saved_credential(known[index].ssid,known[index].security,&saved);
        else if (w->scan_ready && !completed) result=-ENOENT; /* No matching AP in a fresh scan. */
        else result=load_profile(&saved); /* Legacy primary, or bounded scan timeout. */
        w->scan_ready=0;
        if (!result && (!completed || strcmp(ssid,saved.ssid) || current_security!=saved.security)) {
            ++w->reapply_attempts;
            w->reapply_inflight=1; auto_indicator(1);
            index=saved_index(saved.ssid,saved.security);
            if (index>=0) known[index].retry_after=now+SAVED_RETRY_MS;
            result=connect_network(w,&saved);
            if(!result) w->reapply_done=1;
            else if(w->reapply_attempts>=3) {
                w->reapply_done=1;
                publish(NULL,"Saved Wi-Fi profile could not be applied; select a network to retry");
            } else w->reapply_after=now+2000;
            if(result && !w->active) { w->reapply_inflight=0; auto_indicator(0); }
        } else {
            w->reapply_done=1;
            if(result && result!=-ENOENT) publish(NULL,"Saved Wi-Fi profile is unavailable or invalid");
        }
        erase(&saved,sizeof(saved));
    } else if (w->reapply_done && !completed && known_count>0) {
        if (w->scan_ready) {
            w->scan_ready=0;
            int index=visible_saved();
            XtWifiConnectRequest saved={0};
            if (index>=0 && !saved_credential(known[index].ssid,known[index].security,&saved)) {
                known[index].retry_after=now+SAVED_RETRY_MS;
                w->reapply_inflight=1; auto_indicator(1);
                if (connect_network(w,&saved) && !w->active) {
                    w->reapply_inflight=0; auto_indicator(0);
                }
            }
            erase(&saved,sizeof(saved));
        } else if (!w->scan_deadline && now>=w->next_saved_scan) {
            scan_networks(w,0);
        }
    } else if (completed) w->scan_ready=0;

}
/* Per-interface control events have optional <priority>, then the event
 * name and id. The quoted SSID precedes reason; its contents are user data. */
static const char *event_body(const char *event) {
    if (*event != '<') return event;
    const char *p = event + 1;
    if (!isdigit((unsigned char)*p)) return "";
    while (isdigit((unsigned char)*p)) ++p;
    return *p == '>' ? p + 1 : "";
}
static int event_is(const char *event,const char *name) {
    size_t len=strlen(name);
    return !strncmp(event,name,len) && (!event[len] || isspace((unsigned char)event[len]));
}
static int candidate_wrong_key(const char *event,int candidate) {
    static const char header[]="CTRL-EVENT-SSID-TEMP-DISABLED id=";
    static const char rejected[]=" reason=WRONG_KEY";
    event=event_body(event);
    if (strncmp(event,header,sizeof(header)-1)) return 0;
    const char *id=event+sizeof(header)-1;
    char *end;
    if (!isdigit((unsigned char)*id) || strtol(id,&end,10)!=candidate || *end!=' ') return 0;
    const char *quote=strrchr(end,'"');
    const char *reason=strstr(quote?quote+1:end," reason=");
    if (!reason || strncmp(reason,rejected,sizeof(rejected)-1)) return 0;
    char next=reason[sizeof(rejected)-1];
    return !next || isspace((unsigned char)next);
}
static void event_received(Worker *w, char *event) {
    const char *body=event_body(event);
    if (event_is(body, "CTRL-EVENT-SCAN-RESULTS") && w->scan_deadline) {
        char *reply = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, REPLY_SIZE);
        w->scan_deadline = 0;
        if (reply && !command(w, "SCAN_RESULTS", reply, REPLY_SIZE, 0) && strncmp(reply, "FAIL", 4)) {
            parse_scan(reply); finish_scan(w, 0); w->scan_ready=1; w->poll_at=0;
            if (w->startup_scan && !w->reapply_attempts) w->reapply_after=0;
        } else {
            set_scanning(0);
            finish_scan(w, -EIO);
            publish(NULL, "Wi-Fi scan results unavailable");
        }
        xiaotai_mem_free(reply);
    }
    if (w->active && !w->rollback_pending && candidate_wrong_key(event,w->candidate)) {
        int i=saved_index(w->target.ssid,w->target.security);
        XtWifiConnectRequest prior={0};
        if (i>=0 && !saved_credential(w->target.ssid,w->target.security,&prior) &&
            !make_psk(&prior) && !strcasecmp(prior.password,w->target.password)) {
            pthread_mutex_lock(&net.lock);
            known[i].rejected=1;
            refresh_saved_rows_locked();
            pthread_mutex_unlock(&net.lock);
            exclude_rejected_profiles(w);
        }
        erase(&prior,sizeof(prior));
        fail_connect(w, "Wi-Fi authentication failed; restoring previous network", 1);
    }
    if (event_is(body,"CTRL-EVENT-DISCONNECTED")) { interrupt_lease(w); w->poll_at=0; }
    else if (event_is(body,"CTRL-EVENT-CONNECTED")) w->poll_at=0;
}
static void handle_forget(Worker *w,const Request *req) {
    const char *ssid=req->connect.ssid;
    XtWifiSecurity security=req->connect.security;
    int rc=forget_runtime_check(w,ssid,security,req->allow_current);
    int changed=0, keep_marker=1;
    if (!rc) {
        int marker=profile_forgotten(ssid,security);
        if (marker<0) rc=marker;
        else if (marker || saved_index(ssid,security)>=0) {
            rc=forget_profile(ssid,security);
            changed=profile_forgotten(ssid,security)>0;
            reload_saved(NULL);
            if (!rc) rc=forget_runtime_cleanup(w,ssid,security,req->allow_current,&keep_marker);
            if (!rc && !keep_marker) rc=finish_forget(ssid,security);
            refresh_forget_cache(w);
        }
    }
    const char *error=rc==-ESTALE?"Wi-Fi changed; confirm the current network again":
        rc==-EBUSY?"Wi-Fi in use; finish the current operation and retry":
        changed?"Wi-Fi removal incomplete; retry to finish":"Wi-Fi settings could not be removed; retry";
    publish(rc?NULL:"Wi-Fi network forgotten",rc?error:"");
    pthread_mutex_lock(&net.lock);
    if (req->profile) { pthread_mutex_unlock(&net.lock); profile_finish(REQ_FORGET, rc); return; }
    net.snapshot.forget_result=rc;
    ++net.snapshot.forget_generation; ++net.snapshot.generation;
    net.connect_reserved=0;
    pthread_mutex_unlock(&net.lock);
}
/* While the control socket is down, expire admitted operations even
 * behind legacy requests that can only run on reconnection. */
static bool dequeue_ready(Request *out, bool connected, int64_t now)
{
    pthread_mutex_lock(&net.lock);
    unsigned skip = 0;
    while (!connected && skip < net.count) {
        const Request *r = &net.requests[(net.head + skip) % REQUEST_COUNT];
        if (r->profile && now >= r->deadline) break;
        ++skip;
    }
    bool ready = skip < net.count;
    if (ready) {
        *out = net.requests[(net.head + skip) % REQUEST_COUNT];
        for (; skip > 0; --skip)
            net.requests[(net.head + skip) % REQUEST_COUNT] = net.requests[(net.head + skip - 1) % REQUEST_COUNT];
        erase(&net.requests[net.head], sizeof *out);
        net.head = (net.head + 1) % REQUEST_COUNT;
        --net.count;
    }
    pthread_mutex_unlock(&net.lock);
    return ready;
}
static void *run(void *unused) {
    (void)unused;
    Worker w = {.command = -1, .events = -1, .candidate = -1, .previous = -1};
    reload_saved(NULL);
    unsigned serial = 0;
    int64_t retry_at = 0;
    while (!atomic_load(&net.stop)) {
        int64_t now = monotonic_ms();
        if ((w.command < 0 || w.events < 0) && now >= retry_at) {
            if(serial) {
                /* Events can be lost while detached. Preserve a working link
                 * during a control outage only while its kernel IPv4 remains. */
                char ip[16]; int present=get_ipv4(ip);
                pthread_mutex_lock(&net.lock);
                int gone=net.snapshot.has_ip && (!present || strcmp(ip,net.snapshot.ipv4));
                pthread_mutex_unlock(&net.lock);
                if(gone)unavailable();
                interrupt_lease(&w);
            }
            if (w.command >= 0) close(w.command);
            if (w.events >= 0) close(w.events);
            w.command = open_control(++serial); w.events = open_control(++serial);
            char reply[64];
            if (w.command < 0 || w.events < 0 || command_fd(w.events, "ATTACH", reply, sizeof(reply), 0) || strcmp(reply, "OK\n")) {
                if (w.command >= 0) close(w.command);
                if (w.events >= 0) close(w.events);
                w.command = w.events = -1; retry_at = now + 2000;
                publish("Wi-Fi control unavailable", "Waiting for the system Wi-Fi service");
            } else {
                refresh_forget_cache(&w);
                if(w.have_markers && !(atomic_load(&net.runtime_hint)&XT_WIFI_HOLD_LINK))
                    (void)reconcile_forgotten(&w,NULL,XT_WIFI_UNSUPPORTED,0,NULL);
                if(!w.rollback_pending)publish("Wi-Fi ready","");
                w.poll_at=0;
            }
        }
        if(w.rollback_pending==1) rollback(&w);
        if((w.rollback_pending==2 || w.rollback_pending==3) &&
            (now>=w.rollback_deadline || now>=w.rollback_limit)) rollback_retry(&w);
        if (w.profile_deferred && now >= w.deferred_deadline) {
            w.profile_deferred = false;
            w.manual_pending = 0;
            erase(&w.manual_request, sizeof w.manual_request);
            connect_release_reservation();
            profile_finish(REQ_CONNECT, -ETIMEDOUT);
        }
        {
            Request request;
            if (dequeue_ready(&request, w.command >= 0, now)) {
                if (request.profile && monotonic_ms() >= request.deadline) {
                    if (request.kind==REQ_CONNECT || request.kind==REQ_SAVED) connect_release_reservation();
                    profile_finish(request.kind, -ETIMEDOUT);
                }
                else if (request.kind == REQ_SCAN) {
                    w.profile_scan |= request.profile;
                    scan_networks(&w,1);
                }
                else if (request.kind==REQ_FORGET) handle_forget(&w,&request);
                else if (request.kind == REQ_CONNECT || request.kind == REQ_SAVED) {
                    if (request.kind==REQ_CONNECT && request.connect.security!=XT_WIFI_OPEN) {
                        int index=saved_index(request.connect.ssid,request.connect.security);
                        if (index>=0 && known[index].hidden) request.connect.hidden=1;
                    }
                    if (request.kind==REQ_SAVED &&
                        (!saved_usable(request.connect.ssid,request.connect.security) ||
                         saved_credential(request.connect.ssid,request.connect.security,&request.connect))) {
                        publish(NULL,"Saved Wi-Fi profile is unavailable or invalid");
                        connect_release_reservation();
                        if (request.profile) profile_finish(REQ_CONNECT, -ENOENT);
                        erase(&request,sizeof(request)); continue;
                    }
                    w.reapply_done=1;
                    if(w.active && w.reapply_inflight && !w.profile_join) {
                        erase(&w.manual_request,sizeof(w.manual_request));
                        w.manual_request=request.connect; w.manual_pending=1; auto_indicator(0);
                        w.profile_deferred = request.profile;
                        if(!w.rollback_pending) {
                            publish("Changing network","");
                            rollback(&w);
                        }
                        /* Give a manual join its own timeout after restoring the radio. */
                        w.deferred_deadline = w.rollback_limit + net.timeout_ms;
                    } else if (w.active || w.profile_join) {
                        /* A raw station command must not take over an admitted join. */
                        connect_release_reservation();
                        if (request.profile) profile_finish(REQ_CONNECT, -EBUSY);
                    } else {
                        erase(&w.manual_request,sizeof(w.manual_request)); w.manual_pending=0;
                        w.reapply_inflight=0; auto_indicator(0);
                        w.profile_join = request.profile;
                        w.profile_error = 0;
                        int rc = connect_network(&w, &request.connect);
                        connect_release_reservation();
                        if (rc && !w.active) finish_join(&w, rc, -1);
                    }
                }
                else {
                    startup_lease_clear(&w);
                    w.reapply_done=1;
                    int cancelled_pending = w.manual_pending;
                    w.reapply_inflight = w.manual_pending = 0;
                    erase(&w.manual_request, sizeof w.manual_request);
                    end_attempt(&w, false);
                    if (ok(&w, "DISCONNECT", 0)) publish(NULL, "Unable to disconnect Wi-Fi");
                    else publish("Disconnected", "");
                    w.rollback_pending = 0;
                    dhcp_clear(&w);
                    unavailable();
                    if (cancelled_pending) connect_release_reservation();
                    if (w.profile_deferred) w.profile_join = true;
                    w.profile_deferred = false;
                    finish_join(&w, -ESHUTDOWN, 0);
                    w.poll_at = 0;
                }
                erase(&request, sizeof(request));
            }
            if (now >= w.poll_at && w.command >= 0) {
                update_status(&w); w.poll_at = monotonic_ms() + (w.active || w.startup_lease_pending ? 200 : 1000);
            }
            if(w.manual_pending && !w.active && w.command>=0) {
                XtWifiConnectRequest manual=w.manual_request;
                erase(&w.manual_request,sizeof(w.manual_request)); w.manual_pending=0;
                w.reapply_inflight=0; auto_indicator(0);
                w.profile_join = w.profile_deferred;
                w.profile_deferred = false;
                w.profile_error = 0;
                int rc = connect_network(&w,&manual);
                erase(&manual,sizeof(manual));
                connect_release_reservation();
                if (rc && !w.active) finish_join(&w, rc, -1);
            }
        }
        if (w.active && !w.rollback_pending && now >= w.connect_deadline) {
            w.profile_error = -ETIMEDOUT;
            fail_connect(&w, w.associated ? "No IP address received; restoring previous network" : "Connection timed out; restoring previous network", 0);
        }
        if (!w.active) finish_join(&w, w.profile_error ? w.profile_error : -EIO, -1);
        if(w.startup_lease_pending && now>=w.startup_lease_deadline)startup_lease_failed(&w);
        if (w.scan_deadline && now >= w.scan_deadline) {
            w.scan_deadline = 0; set_scanning(0); finish_scan(&w, -ETIMEDOUT); publish(NULL, "Wi-Fi scan timed out");
        }
        if(now>=w.dhcp_reconcile_at) {
            pid_t pid=0; uint64_t start=0;
            int fd=dhcp_select(&w,&pid,&start,0);
            if(fd>=0) close(fd);
            (void)dhcp_reap(&w);
            int connected=0;
            pthread_mutex_lock(&net.lock);
            connected=net.snapshot.state==XT_NETWORK_CONNECTED && !net.snapshot.connecting && !net.count;
            pthread_mutex_unlock(&net.lock);
            /* Recover an idle associated interface after the OEM has killed
             * udhcpc. Do not spawn for a deliberate disconnect/offline state. */
            if(fd==-ESRCH && connected && w.command>=0 && w.events>=0) {
                int owner=dhcp_select(&w,&pid,&start,1);
                if(owner>=0) close(owner);
                else if(owner!=w.dhcp_recovery_error)
                    fprintf(stderr,"[wifi] DHCP owner recovery failed: %d; retrying\n",-owner);
                w.dhcp_recovery_error=owner<0?owner:0;
                w.dhcp_reconcile_at=now+5000;
            } else {
                if(fd>=0 || !connected)w.dhcp_recovery_error=0;
                w.dhcp_reconcile_at=now+1000;
            }
        }
        gateway_recovery(&w);
        struct pollfd fds[2] = {{net.wake[0], POLLIN, 0}, {w.events, POLLIN, 0}};
        if (poll(fds, 2, 100) > 0) {
            if (fds[0].revents & POLLIN) { char bytes[32]; while (read(net.wake[0], bytes, sizeof(bytes)) > 0) {} }
            if (fds[1].revents & POLLIN) {
                char event[2048]; ssize_t n = recv(w.events, event, sizeof(event)-1, MSG_DONTWAIT);
                if (n > 0) { event[n] = 0; event_received(&w, event); }
            }
            if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) { close(w.events); w.events = -1; }
        }
    }
    if (w.active && w.command < 0) w.command = open_control(++serial);
    end_attempt(&w, true);
    (void)dhcp_reap(&w);
    dhcp_clear(&w);
    erase(&w.target, sizeof(w.target));
    erase(&w.manual_request,sizeof(w.manual_request));
    if (w.command >= 0) close(w.command);
    if (w.events >= 0) close(w.events);
    return NULL;
}

int xt_wifi_start(const XtWifiOptions *options)
{
    if (!options || !options->interface || !options->state_dir || !options->run_dir)
        return -EINVAL;
    const char *interface = options->interface;
    const char *directory = options->state_dir;
    const char *run_directory = options->run_dir;
    const char *parent = options->control_dir ? options->control_dir : "/run/wpa_supplicant";
    unsigned timeout = options->timeout_ms ? options->timeout_ms : 30000;
    if (!*interface || strnlen(interface, sizeof(net.interface)) >= sizeof(net.interface) ||
        !strcmp(interface, ".") || !strcmp(interface, "..") ||
        *directory != '/' || strnlen(directory, sizeof(net.state_dir)) >= sizeof(net.state_dir) ||
        *run_directory != '/' || strnlen(run_directory, sizeof(net.run_dir)) >= sizeof(net.run_dir) ||
        *parent != '/' || strnlen(parent, sizeof(net.control)) >= sizeof(net.control) ||
        timeout < 1000 || timeout > 120000)
        return -EINVAL;
    for (const unsigned char *p = (const unsigned char *)interface; *p; ++p)
        if (!isalnum(*p) && *p != '_' && *p != '-' && *p != '.') return -EINVAL;
    char control[sizeof(net.control)];
    int n = snprintf(control, sizeof(control), "%s/%s", parent, interface);
    if (n < 0 || (size_t)n >= sizeof(control)) return -EINVAL;
    pthread_mutex_lock(&net.lock);
    if (net.started) { pthread_mutex_unlock(&net.lock); return -EALREADY; }
    /* A previous interface's cache must not be visible before reload. */
    known_count = 0;
    uint64_t revision = net.snapshot.generation + 1;
    memset(&net.snapshot, 0, sizeof(net.snapshot));
    net.snapshot.generation = revision ? revision : 1;
    memset(&net.profiles, 0, sizeof net.profiles);
    net.profiles.candidate_security = XT_WIFI_UNSUPPORTED;
    net.snapshot.state = XT_NETWORK_STARTING; net.snapshot.current_security=XT_WIFI_UNSUPPORTED;
    copy_text(net.interface, sizeof(net.interface), interface);
    copy_text(net.control, sizeof(net.control), control);
    copy_text(net.state_dir, sizeof(net.state_dir), directory);
    copy_text(net.run_dir, sizeof(net.run_dir), run_directory);
    net.timeout_ms = timeout;
    net.count = net.head = 0; net.connect_reserved=0; atomic_store(&net.stop, 0);
    atomic_store(&net.runtime_hint,0);atomic_store(&net.runtime_online_epoch,0);
    atomic_store(&net.intent_epoch,0);atomic_store(&net.deliberate_disconnect,0);
    if (pipe2(net.wake, O_NONBLOCK | O_CLOEXEC)) { int result = -errno; pthread_mutex_unlock(&net.lock); return result; }
    /* The supplicant and process discovery calls use bounded response
     * buffers. Do not depend on the much smaller default stack of some
     * embedded C libraries. */
    pthread_attr_t attr;
    int result = pthread_attr_init(&attr);
    if (!result) {
        result = pthread_attr_setstacksize(&attr, 256u * 1024u);
        if (!result) result = pthread_create(&net.worker, &attr, run, NULL);
        pthread_attr_destroy(&attr);
    }
    if (result) { close(net.wake[0]); close(net.wake[1]); net.wake[0] = net.wake[1] = -1; }
    else net.started = 1;
    pthread_mutex_unlock(&net.lock);
    return -result;
}
void xt_wifi_stop(void) {
    pthread_mutex_lock(&net.lock);
    if (!net.started) { pthread_mutex_unlock(&net.lock); return; }
    atomic_store(&net.stop, 1);
    ssize_t wake_result = write(net.wake[1], "x", 1);
    (void)wake_result; /* Nonblocking: a full pipe already wakes the worker. */
    pthread_mutex_unlock(&net.lock);
    pthread_join(net.worker, NULL);
    pthread_mutex_lock(&net.lock);
    close(net.wake[0]); close(net.wake[1]); net.wake[0] = net.wake[1] = -1;
    erase(net.requests, sizeof(net.requests)); net.count = net.head = 0; net.connect_reserved=0;
    memset(&net.snapshot.aps, 0, sizeof(net.snapshot.aps));
    net.snapshot.ap_count = 0;
    net.started = 0; net.snapshot.state = XT_NETWORK_STOPPED; net.snapshot.current_security=XT_WIFI_UNSUPPORTED;
    net.snapshot.has_ip=net.snapshot.saved=0; net.snapshot.ipv4[0]=net.snapshot.current_ssid[0]=0;
    net.snapshot.connecting_ssid[0]=0;
    net.snapshot.scanning = net.snapshot.connecting = net.snapshot.automatic_connecting = 0; ++net.snapshot.generation;
    unsigned held = profile_finish_locked(REQ_SCAN, -ESHUTDOWN);
    held += profile_finish_locked(REQ_CONNECT, -ESHUTDOWN);
    held += profile_finish_locked(REQ_FORGET, -ESHUTDOWN);
    pthread_mutex_unlock(&net.lock);
    for (unsigned i = 0; i < held; ++i) xt_station_change_end();
}
int xt_wifi_snapshot(XtNetworkSnapshot *out) {
    if (!out) return -EINVAL;
    pthread_mutex_lock(&net.lock); *out = net.snapshot; pthread_mutex_unlock(&net.lock);
    return 0;
}
static int enqueue_locked(const Request *request) {
    int connect_request=request->kind==REQ_CONNECT || request->kind==REQ_SAVED;
    int result = 0;
    if (!net.started || atomic_load(&net.stop)) result = -ESHUTDOWN;
    else if(connect_request) {
        int busy=net.connect_reserved || net.profiles.join || (net.snapshot.connecting && !net.snapshot.automatic_connecting);
        if(busy) result=-EBUSY;
    }
    else if(request->kind==REQ_FORGET) {
        int current=net.snapshot.state==XT_NETWORK_CONNECTED &&
            net.snapshot.current_security==request->connect.security &&
            !strcmp(net.snapshot.current_ssid,request->connect.ssid);
        if(net.connect_reserved || net.profiles.join || net.snapshot.connecting ||
            (current && (atomic_load(&net.runtime_hint)&XT_WIFI_HOLD_LINK))) result=-EBUSY;
        else if(current && !request->allow_current) result=-ESTALE;
    }
    if(!result && net.count == REQUEST_COUNT) result = -EAGAIN;
    if(!result) {
        atomic_fetch_add(&net.intent_epoch,1);
        if(request->kind==REQ_DISCONNECT)atomic_store(&net.deliberate_disconnect,1);
        else if(connect_request)atomic_store(&net.deliberate_disconnect,0);
        net.requests[(net.head + net.count) % REQUEST_COUNT] = *request; ++net.count;
        if(connect_request || request->kind==REQ_FORGET) net.connect_reserved=1;
        if(connect_request && net.snapshot.automatic_connecting) {
            net.snapshot.automatic_connecting=0; ++net.snapshot.generation;
        }
        ssize_t wake_result = write(net.wake[1], "x", 1);
        (void)wake_result;
    }
    return result;
}
static int enqueue(const Request *request) {
    pthread_mutex_lock(&net.lock);
    int result = enqueue_locked(request);
    pthread_mutex_unlock(&net.lock);
    return result;
}
int xt_wifi_request_scan(void) { Request r = {.kind = REQ_SCAN}; return enqueue(&r); }
int xt_wifi_is_saved(const char *ssid,XtWifiSecurity security) {
    if (!ssid || !*ssid || strnlen(ssid,33)>XT_WIFI_SSID_BYTES) return 0;
    pthread_mutex_lock(&net.lock);
    int found=net.started && saved_index(ssid,security)>=0;
    pthread_mutex_unlock(&net.lock);
    return found;
}
int xt_wifi_request_saved(const char *ssid, XtWifiSecurity security) {
    if (!ssid || !ssid[0] || strnlen(ssid,XT_WIFI_SSID_BYTES+1)>XT_WIFI_SSID_BYTES ||
        security<XT_WIFI_OPEN || security>XT_WIFI_WPA2_PSK) return -EINVAL;
    int found=0;
    pthread_mutex_lock(&net.lock);
    for (size_t i=0;i<net.snapshot.ap_count;++i) {
        XtWifiAccessPoint *ap=&net.snapshot.aps[i];
        if (ap->saved && ap->security==security && !strcmp(ap->ssid,ssid)) { found=ap->saved;break; }
    }
    pthread_mutex_unlock(&net.lock);
    if (!found) return -ENOENT;
    if (found==2) return -EKEYREJECTED;
    Request r={.kind=REQ_SAVED,.connect.security=security};
    copy_text(r.connect.ssid,sizeof(r.connect.ssid),ssid);
    return enqueue(&r);
}
int xt_wifi_request_forget(const char *ssid,XtWifiSecurity security,int allow_current) {
    if (!ssid || !*ssid || strnlen(ssid,33)>XT_WIFI_SSID_BYTES || security<XT_WIFI_OPEN ||
        security>XT_WIFI_WPA2_PSK || (allow_current!=0 && allow_current!=1)) return -EINVAL;
    Request r={.kind=REQ_FORGET,.connect.security=security,.allow_current=allow_current};
    copy_text(r.connect.ssid,sizeof(r.connect.ssid),ssid);
    return enqueue(&r);
}
int xt_wifi_request_disconnect(void) { Request r = {.kind = REQ_DISCONNECT}; return enqueue(&r); }
void xt_wifi_set_link_policy(unsigned flags) {
    unsigned hint=RUNTIME_REPORTED | (flags & (XT_WIFI_PATH_CONFIRMED | XT_WIFI_HOLD_LINK));
    unsigned previous=atomic_exchange(&net.runtime_hint,hint);
    if ((hint & XT_WIFI_PATH_CONFIRMED) && !(previous & XT_WIFI_PATH_CONFIRMED))
        atomic_fetch_add(&net.runtime_online_epoch,1);
}
int xt_wifi_request_connect(const XtWifiConnectRequest *request) {
    int result = validate_request(request);
    if (result) return result;
    Request r = {.kind = REQ_CONNECT, .connect = *request};
    result = enqueue(&r); erase(&r, sizeof(r)); return result;
}

/* The station's queue and credential store remain the sole owners. Readers
 * only copy cached fields. Never expose BSSIDs, control paths or keys. */
static xiaotai_net_security_t profile_security(XtWifiSecurity security)
{
    switch (security) {
    case XT_WIFI_OPEN: return XIAOTAI_NET_SECURITY_OPEN;
    case XT_WIFI_WPA_PSK: return XIAOTAI_NET_SECURITY_WPA;
    case XT_WIFI_WPA2_PSK: return XIAOTAI_NET_SECURITY_WPA2;
    case XT_WIFI_WEP: return XIAOTAI_NET_SECURITY_WEP;
    case XT_WIFI_SAE: return XIAOTAI_NET_SECURITY_WPA3;
    case XT_WIFI_ENTERPRISE: return XIAOTAI_NET_SECURITY_ENTERPRISE;
    default: return XIAOTAI_NET_SECURITY_OTHER;
    }
}

static xiaotai_err_t profile_error(int result)
{
    switch (result) {
    case 0: return XIAOTAI_OK;
    case -EAGAIN:
    case -EBUSY: return XIAOTAI_ERR_BUSY;
    case -ENOENT: return XIAOTAI_ERR_NOT_FOUND;
    case -ESHUTDOWN: return XIAOTAI_ERR_INVALID_STATE;
    case -EINVAL: return XIAOTAI_ERR_INVALID_ARG;
    case -ESTALE:
    case -EKEYREJECTED: return XIAOTAI_ERR_NOT_ALLOWED;
    case -ENOTSUP: return XIAOTAI_ERR_NOT_SUPPORTED;
    case -ETIMEDOUT: return XIAOTAI_ERR_TIMEOUT;
    default: return XIAOTAI_FAIL;
    }
}

static xiaotai_err_t profile_lock(uint64_t revision)
{
    if (pthread_mutex_trylock(&net.lock)) return XIAOTAI_ERR_BUSY;
    if (!net.started || atomic_load(&net.stop) ||
        (revision && revision != net.snapshot.generation)) {
        pthread_mutex_unlock(&net.lock);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_profiles(xiaotai_net_profiles_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = profile_lock(0);
    if (err) return err;
    const XtNetworkSnapshot *s = &net.snapshot;
    *out = (xiaotai_net_profiles_t){
        .revision = s->generation,
        .scan_sequence = net.profiles.scan_sequence,
        .connect_sequence = net.profiles.connect_sequence,
        .scan_error = profile_error(net.profiles.scan_result),
        .connect_error = profile_error(net.profiles.connect_result),
        .forget_sequence = s->forget_generation,
        .forget_error = profile_error(s->forget_result),
        .rejected_sequence = s->manual_wrong_key_generation,
        .count = (uint16_t)s->ap_count,
        .scanning = s->scanning,
        .connecting = s->connecting,
        .automatic = s->connecting && s->automatic_connecting,
        .candidate_security = profile_security(net.profiles.candidate_security),
        .current_security = s->state == XT_NETWORK_CONNECTED && s->current_ssid[0]
                                 ? profile_security(s->current_security) : XIAOTAI_NET_SECURITY_OTHER,
    };
    if (s->state == XT_NETWORK_CONNECTED) copy_text(out->current, sizeof(out->current), s->current_ssid);
    copy_text(out->candidate, sizeof(out->candidate), s->connecting_ssid);
    pthread_mutex_unlock(&net.lock);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_profile_row(uint64_t revision, uint16_t index,
                                      xiaotai_net_network_t *out, bool *rejected)
{
    if (!out || !rejected || !revision) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = profile_lock(revision);
    if (err) return err;
    if (index >= net.snapshot.ap_count) {
        err = XIAOTAI_ERR_NOT_FOUND;
    } else {
        const XtWifiAccessPoint *ap = &net.snapshot.aps[index];
        *out = (xiaotai_net_network_t){
            .available = true,
            .signal_valid = ap->signal_dbm >= INT8_MIN,
            .signal_dbm = ap->signal_dbm >= INT8_MIN ? (int8_t)ap->signal_dbm : 0,
            .security = profile_security(ap->security),
            .secure = ap->security != XT_WIFI_OPEN,
            .supported = ap->security == XT_WIFI_OPEN || ap->security == XT_WIFI_WPA_PSK ||
                         ap->security == XT_WIFI_WPA2_PSK,
            .saved = ap->saved != 0,
        };
        copy_text(out->ssid, sizeof(out->ssid), ap->ssid);
        *rejected = ap->saved == 2;
    }
    pthread_mutex_unlock(&net.lock);
    return err;
}

static xiaotai_err_t profile_request(const xiaotai_net_profile_request_t *in, Request *r)
{
    const xiaotai_net_credentials_t *c = &in->credentials;
    if (in->op == XIAOTAI_NET_PROFILE_SCAN) {
        r->kind = REQ_SCAN;
        return (in->revision || in->security || in->hidden || in->allow_current ||
                *c->ssid || *c->password) ? XIAOTAI_ERR_INVALID_ARG : XIAOTAI_OK;
    }
    switch (in->op) {
    case XIAOTAI_NET_PROFILE_CONNECT: r->kind = REQ_CONNECT; break;
    case XIAOTAI_NET_PROFILE_REUSE: r->kind = REQ_SAVED; break;
    case XIAOTAI_NET_PROFILE_FORGET: r->kind = REQ_FORGET; break;
    default: return XIAOTAI_ERR_INVALID_ARG;
    }
    if ((!in->revision && !in->hidden) || (in->allow_current && r->kind != REQ_FORGET) ||
        (r->kind != REQ_CONNECT && (in->hidden || *c->password)) ||
        !*c->ssid || strnlen(c->ssid, sizeof(c->ssid)) >= sizeof(r->connect.ssid) ||
        strnlen(c->password, sizeof(c->password)) >= sizeof(r->connect.password))
        return XIAOTAI_ERR_INVALID_ARG;
    if ((unsigned)in->security > XIAOTAI_NET_SECURITY_OTHER) return XIAOTAI_ERR_INVALID_ARG;
    switch (in->security) {
    case XIAOTAI_NET_SECURITY_OPEN: r->connect.security = XT_WIFI_OPEN; break;
    case XIAOTAI_NET_SECURITY_WPA: r->connect.security = XT_WIFI_WPA_PSK; break;
    case XIAOTAI_NET_SECURITY_WPA2: r->connect.security = XT_WIFI_WPA2_PSK; break;
    default: return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    r->allow_current = in->allow_current;
    r->connect.hidden = in->hidden;
    copy_text(r->connect.ssid, sizeof(r->connect.ssid), c->ssid);
    copy_text(r->connect.password, sizeof(r->connect.password), c->password);
    if (r->kind == REQ_CONNECT) return profile_error(validate_request(&r->connect));
    for (const unsigned char *p = (const unsigned char *)c->ssid; *p; ++p)
        if (*p < 32 || *p == 127) return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_OK;
}

static xiaotai_err_t profile_admit_locked(const Request *r)
{
    const XtWifiConnectRequest *c = &r->connect;
    const XtNetworkSnapshot *s = &net.snapshot;
    if (r->kind != REQ_SCAN && !c->hidden) {
        size_t index = 0;
        while (index < s->ap_count && (s->aps[index].security != c->security ||
               strcmp(s->aps[index].ssid, c->ssid))) ++index;
        bool current = s->state == XT_NETWORK_CONNECTED &&
                       s->current_security == c->security && !strcmp(s->current_ssid, c->ssid);
        if (index == s->ap_count && !(current && r->kind == REQ_FORGET))
            return XIAOTAI_ERR_NOT_FOUND;
        if (r->kind != REQ_CONNECT && saved_index(c->ssid, c->security) < 0)
            return XIAOTAI_ERR_NOT_FOUND;
        if (r->kind == REQ_SAVED && s->aps[index].saved == 2)
            return XIAOTAI_ERR_NOT_ALLOWED;
        if (r->kind == REQ_FORGET && current && !r->allow_current)
            return XIAOTAI_ERR_NOT_ALLOWED;
    }
    bool *pending = r->kind == REQ_SCAN ? &net.profiles.scan :
                    r->kind == REQ_FORGET ? &net.profiles.forget : &net.profiles.join;
    if (*pending) return XIAOTAI_ERR_BUSY;
    int rc = enqueue_locked(r);
    if (!rc) *pending = true;
    return profile_error(rc);
}

xiaotai_err_t xiaotai_net_profile_submit(const xiaotai_net_profile_request_t *in)
{
    if (!in) return XIAOTAI_ERR_INVALID_ARG;
    Request r = {0};
    xiaotai_err_t err = profile_request(in, &r);
    if (!err) err = xt_station_change_begin();
    const bool acquired = !err;
    if (!err) err = profile_lock(in->revision);
    if (!err) {
        r.profile = true;
        r.deadline = monotonic_ms() + net.timeout_ms;
        err = profile_admit_locked(&r);
        pthread_mutex_unlock(&net.lock);
    }
    if (err && acquired) xt_station_change_end();
    erase(&r, sizeof(r));
    return err;
}
