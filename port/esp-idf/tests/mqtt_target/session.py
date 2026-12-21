# SPDX-License-Identifier: MIT
"""Exercise the port's real loop hook with no native link notifications."""
import subprocess
import tempfile
from pathlib import Path

port = Path(__file__).resolve().parents[3]
stock = (port / "esp-idf/mqtt_stock.inc").read_text()
hook = stock[stock.index("int __real_outbox_delete_expired"):stock.index("static bool stock_event_copy")]
submit = stock[stock.index("static xiaotai_err_t stock_subscribe("):stock.index("static xiaotai_err_t stock_publish(")]
helpers = stock[stock.index("typedef struct pending_sub"):stock.index("struct mqtt_stock {")] if "typedef struct pending_sub" in stock else ""
if "static void prune_subscriptions" in stock:
    hook = stock[stock.index("static void prune_subscriptions"):stock.index("int __real_outbox_delete_expired")] + hook
code = """
#include "mqtt_result.h"
#include <stdlib.h>
#include <stdatomic.h>
#include <stdio.h>
typedef int esp_mqtt_topic_t, outbox_handle_t, outbox_tick_t;
typedef struct { int error_type, esp_tls_last_esp_err; } esp_mqtt_error_codes_t;
typedef struct { esp_mqtt_error_codes_t *error_handle; } esp_mqtt_event_t;
enum { MQTT_STATE_INIT, MQTT_STATE_WAIT_RECONNECT, MQTT_STATE_CONNECTED,
       MQTT_EVENT_CONNECTED, MQTT_EVENT_DISCONNECTED, MQTT_EVENT_ERROR,
       MQTT_ERROR_TYPE_TCP_TRANSPORT, ESP_ERR_NO_MEM, MQTT_MSG_TYPE_SUBSCRIBE=8 };
typedef struct { int auto_reconnect, reconnect_timeout_ms; } config_t;
typedef struct {
    int outbox, state, run, reconnect_tick, wait_timeout_ms;
    config_t *config;
    struct { int pending_msg_id; } mqtt_state;
} *esp_mqtt_client_handle_t;
""" + helpers + """
typedef struct { int armed, stopping, link_up; uint64_t epoch; pending_sub_t *subscriptions; } mqtt_stock_t;
struct xiaotai_mqtt {
    mqtt_stock_t *stock; esp_mqtt_client_handle_t native;
    _Atomic bool entered, frozen; bool disabled; xiaotai_mqtt_t *next_client;
};
static xiaotai_mqtt_t *registered_clients;
static int sub, pub=1, submitted, fail;
#define outbox_get(box,id) (sub || pub)
#define outbox_get_size(box) (pub+sub)
#define outbox_delete(box,id,type) do { if ((type)==8 && (id)==7) --sub; else --pub; } while(0)
#define xiaotai_mem_alloc(kind,n) malloc(n)
#define xiaotai_mem_free free
#define portENTER_CRITICAL(...)
#define portEXIT_CRITICAL(...)
#define xiaotai_mutex_lock(...)
#define xiaotai_mutex_unlock(...)
#define MQTT_API_LOCK(...)
#define MQTT_API_UNLOCK(...)
#define stock_connected(c) ((c)->native->state==MQTT_STATE_CONNECTED)
#define esp_mqtt_client_subscribe_multiple(...) (++submitted, ++sub, fail ? -1 : 7)
#define pthread_setspecific(...) 0
#define prepare_transport(c) true
#define platform_tick_get_ms() 1
#define xEventGroupClearBits(...)
#define __real_outbox_delete_expired(a,b,c) fallback(a,b,c)
int fallback(int a,int b,int c){return 0;}
static void stock_event(xiaotai_mqtt_t *c, void *base, int id, void *event) {
    c->stock->link_up=id==MQTT_EVENT_CONNECTED;
    ++c->stock->epoch;
}
""" + hook + submit + """
int main(void) {
    int errors=0;
    for (fail=0; fail<2; ++fail) {
        mqtt_stock_t s={.armed=1,.link_up=1,.epoch=1};
        struct xiaotai_mqtt c={.stock=&s};
        registered_clients=&c;
        c.native=calloc(1,sizeof(*c.native));
        c.native->mqtt_state.pending_msg_id=7;
        c.native->state=MQTT_STATE_CONNECTED;
        int id=0;
        sub=submitted=0;
        stock_subscribe(&c,1,NULL,1,&id);
        int states[]={MQTT_STATE_WAIT_RECONNECT,MQTT_STATE_WAIT_RECONNECT,MQTT_STATE_INIT,MQTT_STATE_CONNECTED};
        for(int i=0;i<4;i++){
            c.native->state=states[i];
            __wrap_outbox_delete_expired(0,0,0);
        }
        id=0;
        int rc=stock_subscribe(&c,1,NULL,1,&id);
        printf("write_failure=%d epoch=%llu remaining_sub=%d pub=%d submissions=%d\\n",
               fail,(unsigned long long)s.epoch,sub,pub,submitted);
        errors += s.epoch!=3 || sub || pub!=1 || submitted!=1 || rc!=XIAOTAI_FAIL || id;
        free(c.native);
    }
    return errors;
}
"""
if not helpers:
    code = code.replace("pending_sub_t *subscriptions;", "")
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "session"
    subprocess.run(["cc", "-std=c11", "-I", port/"include", "-I", port/"esp-idf",
                    "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
    raise SystemExit(subprocess.run([exe], timeout=10).returncode)
