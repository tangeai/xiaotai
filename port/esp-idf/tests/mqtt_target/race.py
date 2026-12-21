# SPDX-License-Identifier: MIT
"""Queue both real stock submissions behind a writer, then change the link."""
from pathlib import Path
import subprocess
import tempfile

port = Path(__file__).resolve().parents[3]
stock = (port / "esp-idf/mqtt_stock.inc").read_text()
source = stock[stock.index("static xiaotai_err_t stock_subscribe("):]
epoch = ", 1" if "uint64_t epoch" in source else ""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "race"
    code = """
#include "mqtt_result.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
typedef int esp_mqtt_topic_t;
typedef struct { pthread_mutex_t writes; uint64_t epoch; } stock_t;
struct xiaotai_mqtt { stock_t *stock; int native; struct { xiaotai_mqtt_config_t value; } config; };
static atomic_int ready, calls, errors;
static int online;
#define xiaotai_mutex_lock(m,t) (++ready,pthread_mutex_lock(m))
#define xiaotai_mutex_unlock(m) pthread_mutex_unlock(m)
#define MQTT_API_LOCK(c)
#define MQTT_API_UNLOCK(c)
#define stock_connected(c,...) (online)
#define esp_mqtt_client_get_outbox_size(c) 0
#define esp_mqtt_client_enqueue(...) (++calls)
#define esp_mqtt_client_publish(...) (++calls)
#define submit_subscription(...) (++calls)
#define esp_mqtt_client_subscribe_multiple(...) (++calls)
static const bool mqtt_guarded_build = true;
""" + source + """
static stock_t s = {.writes=PTHREAD_MUTEX_INITIALIZER};
static xiaotai_mqtt_t client = {.stock=&s};
static void *writer(void *arg) {
    int id=0;
    int rc=arg ? stock_publish(&client@,"p","xx",2,1,0,9,&id)
               : stock_subscribe(&client@,NULL,1,&id);
    if (rc!=XIAOTAI_FAIL || id) ++errors;
    return NULL;
}
int main(void) {
    for (int up=0; up<2; ++up) {
        pthread_t a,b;
        pthread_mutex_lock(&s.writes);
        ready=0; s.epoch=1; online=1;
        pthread_create(&a,NULL,writer,&s);
        pthread_create(&b,NULL,writer,NULL);
        while(ready!=2) {}
        online=up; s.epoch=3;
        pthread_mutex_unlock(&s.writes);
        pthread_join(a,NULL); pthread_join(b,NULL);
    }
    printf("errors=%d submissions=%d\\n",(int)errors,(int)calls);
    return errors || calls;
}
""".replace("@", epoch)
    subprocess.run(["cc", "-std=c11", "-pthread", "-I", port/"include", "-I", port/"esp-idf",
                    "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
    raise SystemExit(subprocess.run([exe], timeout=10).returncode)
