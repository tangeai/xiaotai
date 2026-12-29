#pragma once
#include "liot_os.h"
enum {LIOT_MQTTCLIENT_SUCCESS=0,LIOT_MQTTCLIENT_WOUNDBLOCK=-2, LIOT_MQTTCLIENT_INVALID_PARAM=-1};
enum {LIOT_MQTT_CONNECT_EVENT=1,LIOT_MQTT_DISCONNECT_EVENT,LIOT_MQTT_SUB_EVENT,LIOT_MQTT_PUB_EVENT,LIOT_MQTT_RECONNECT_EVENT,LIOT_MQTT_CLOSE_EVENT};
enum {MQTT_CONN_DEFAULT,MQTT_CONN_CONNECTED,MQTT_CONN_OPEN_FAIL,MQTT_CONN_NOT_OPEN,MQTT_CONN_CONNECT_FAIL,
 MQTT_CONN_RECONNECTING_FAIL,MQTT_CONN_IS_DISCONNECTING,MQTT_CONN_DISCONNECTED,MQTT_CONN_DISCONNECTED_FAIL,
 MQTT_CONN_IS_CLOSING,MQTT_CONN_CLOSED,MQTT_CONN_CLOSED_FAIL,MQTT_CONN_CONNECTING};
#define LIOT_MQTT_VERSION_4 4
typedef struct air_mqtt *liot_mqtt_client_t;
typedef void (*mqtt_event_fn)(liot_mqtt_client_t *,int,void *,void *);
typedef void (*mqtt_publish_fn)(liot_mqtt_client_t *,void *,int,const char *,const unsigned char *,unsigned short);
typedef void (*mqtt_exception_fn)(liot_mqtt_client_t *);
typedef struct {
    int version,pdp_cid,clean_session,kalive_time,delivery_time,delivery_cnt,mqtt_read_buf_len,ping_timeout;
    const char *client_id,*client_user,*client_pass;
} liot_mqtt_client_option;
struct air_mqtt {
    mqtt_event_fn event;mqtt_publish_fn incoming;mqtt_exception_fn exception;
    void *event_arg,*msg_arg;
    volatile int state,stop,active;
    liot_mutex_t lock;
    void *transport;
    uint16_t seq,sub_id,pub_id;
    uint32_t last_io;
    char endpoint[200];
    liot_mqtt_client_option cfg;
};
int liot_mqtt_client_init_ex(liot_mqtt_client_t *,int,mqtt_event_fn,void *);
int liot_mqtt_set_inpub_callback(liot_mqtt_client_t *,mqtt_publish_fn,void *);
int liot_mqtt_client_state(const liot_mqtt_client_t *);
int liot_mqtt_connect(liot_mqtt_client_t *,const char *,void *,void *,const liot_mqtt_client_option *,mqtt_exception_fn);
int liot_mqtt_publish(liot_mqtt_client_t *,const char *,const void *,unsigned short,int,int,void *,void *);
int liot_mqtt_sub_unsub(liot_mqtt_client_t *,const char *,int,void *,void *,int);
int liot_mqtt_disconnect(liot_mqtt_client_t *,void *,void *);
int liot_mqtt_client_deinit(liot_mqtt_client_t *);
