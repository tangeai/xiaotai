/* The modem worker commits samples. The main task may expire a sample
 * even when the modem is blocked. Never notify LVGL under the cache lock.
 * All durations are modulo 2^32 in ms, including uptime rollover. */
#include "route_cache.h"
#include "liot_os.h"

enum { SIGNAL_AGE=6000, ROUTE_AGE=15000, CALL_EVIDENCE=2000, CALL_MAX_AGE=30000 };
static struct {
    tirtc_network_snapshot_t route;
    tirtc_ui_network_t ui;
    uint32_t sampled_at, rx_at, rx_generation;
    char last_ip[sizeof(((tirtc_ui_network_t *)0)->ip_address)];
    bool sampled, dirty, publishing;
} cache;

static void advance(void)
{
    if (!++cache.route.generation) ++cache.route.generation;
    cache.rx_generation = 0;
}
static bool fresh(uint32_t now)
{
    uint32_t age = now - cache.sampled_at;
    return age < ROUTE_AGE || (age < CALL_MAX_AGE &&
           cache.rx_generation == cache.route.generation &&
           now - cache.rx_at < CALL_EVIDENCE);
}
static void expire(uint32_t now)
{
    if (!cache.sampled) return;
    if (cache.route.ready && !fresh(now)) {
        cache.route.ready = false;
        advance();
    }
    uint32_t age = now - cache.sampled_at;
    tirtc_ui_network_t *u = &cache.ui;
    if ((u->network_status_valid || u->network_connecting) && age >= ROUTE_AGE) {
        /* Fresh audio may protect an existing call, never stale radio bars. */
        *u = (tirtc_ui_network_t){.network_message="网络状态采集超时，当前连接未知"};
        cache.dirty = true;
    } else if (age >= SIGNAL_AGE && (u->signal_valid || u->signal_rsrq_valid ||
               u->signal_snr_valid || u->signal_rssi_valid || u->signal_bars)) {
        u->signal_valid = u->signal_snr_valid = false;
        u->signal_rsrq_valid = u->signal_rssi_valid = false;
        u->signal_bars = 0;
        cache.dirty = true;
    }
}
void tirtc_network_note_call_rx(uint32_t generation, int sim)
{
    liot_rtos_enter_critical();
    uint32_t now = liot_rtos_get_running_time();
    if (cache.route.ready && generation == cache.route.generation &&
        sim == cache.route.sim_id && fresh(now)) {
        cache.rx_at = now;
        cache.rx_generation = generation;
    }
    liot_rtos_exit_critical();
}
void tirtc_network_get_snapshot(tirtc_network_snapshot_t *out)
{
    if (!out) return;
    liot_rtos_enter_critical();
    expire(liot_rtos_get_running_time());
    *out = cache.route;
    liot_rtos_exit_critical();
}
bool tirtc_network_is_ready(void)
{
    tirtc_network_snapshot_t r;
    tirtc_network_get_snapshot(&r);
    return r.ready;
}
bool tirtc_network_time_ready(void)
{
    tirtc_network_snapshot_t r;
    tirtc_network_get_snapshot(&r);
    return r.time_valid;
}
void tirtc_network_publish(void)
{
    liot_rtos_enter_critical();
    expire(liot_rtos_get_running_time());
    if (!cache.publishing && cache.dirty) {
        cache.publishing = true;
        do {
            tirtc_ui_network_t copy = cache.ui;
            cache.dirty = false;
            liot_rtos_exit_critical();
            tirtc_ui_publish_network(&copy);
            liot_rtos_enter_critical();
        } while (cache.dirty);
        cache.publishing = false;
    }
    liot_rtos_exit_critical();
}

void air_route_sample(const tirtc_ui_network_t *u, bool online, bool clock_ok)
{
    liot_rtos_enter_critical();
    uint32_t now = liot_rtos_get_running_time();
    expire(now);
    bool ready = online && u->network_connected && u->network_status_valid &&
                 u->sim_state == TIRTC_SIM_READY && u->ip_address[0] != 0;
    if (!cache.route.generation || ready != cache.route.ready ||
        (ready && strncmp(cache.last_ip, u->ip_address, sizeof(cache.last_ip)))) advance();
    if (ready) memcpy(cache.last_ip, u->ip_address, sizeof(cache.last_ip));
    else cache.last_ip[0] = 0;
    cache.route.sim_id = 0;
    cache.route.ready = ready;
    cache.route.time_valid = clock_ok;
    cache.sampled_at = now;
    cache.sampled = true;
    cache.ui = *u;
    cache.dirty = true;
    liot_rtos_exit_critical();
    tirtc_network_publish();
}

void air_route_retrying(void)
{
    liot_rtos_enter_critical();
    if (cache.route.ready) advance();
    cache.route.ready = false;
    cache.sampled = true;
    cache.sampled_at = liot_rtos_get_running_time();
    cache.ui = (tirtc_ui_network_t){.network_connecting=true, .network_message="正在恢复移动网络"};
    cache.dirty = true;
    liot_rtos_exit_critical();
    tirtc_network_publish();
}
