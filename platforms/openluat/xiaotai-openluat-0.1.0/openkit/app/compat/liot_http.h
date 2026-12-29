#pragma once
#include "liot_os.h"
typedef enum {LIOT_HTTPC_METHOD_GET,LIOT_HTTPC_METHOD_POST,LIOT_HTTPC_METHOD_PUT} liot_httpc_method_e;
enum {LIOT_HTTPC_SUCCESS=0,LIOT_HTTPC_ERR_SOCKET_FAILURE=-4,LIOT_HTTPC_READ=1,LIOT_HTTPC_RAW_DATA,
 LIOT_HTTPC_STATUS_CODE,LIOT_HTTPC_SESSION_OPEN,LIOT_HTTPC_SESSION_CLOSE,LIOT_HTTPC_RESPONSE_STATUS,
 LIOT_HTTPC_RESPONSE_COMPLETE,LIOT_HTTPC_RESPONSE_TIMEOUT,LIOT_HTTPC_UPLOAD_START};
enum {LIOT_HTTP_CLIENT_OPT_PDPCID,LIOT_HTTP_CLIENT_OPT_METHOD,LIOT_HTTP_CLIENT_OPT_URL,
 LIOT_HTTP_CLIENT_OPT_READ_FUNC,LIOT_HTTP_CLIENT_OPT_READ_DATA,LIOT_HTTP_CLIENT_OPT_RECV_TIMEOUT,
 LIOT_HTTP_CLIENT_OPT_SEND_TIMEOUT,LIOT_HTTP_CLIENT_OPT_WRITE_FUNC,LIOT_HTTP_CLIENT_OPT_WRITE_DATA,
 LIOT_HTTP_CLIENT_OPT_WRITE_HEADER,LIOT_HTTP_CLIENT_OPT_BODY_DATA_TYPE,LIOT_HTTP_CLIENT_OPT_RAW_REQUEST,
 LIOT_HTTP_CLIENT_OPT_REQUEST_HEADER,LIOT_HTTP_CLIENT_OPT_UPLOAD_LEN};
typedef struct {char *host,*uri;int scheme,port;} liot_httpc_url_s;
typedef struct air_http *liot_http_client_t;
typedef void (*http_event_fn)(liot_http_client_t *,int,int,void *);
typedef int (*http_read_fn)(liot_http_client_t *,void *,char *,int);
typedef int (*http_write_fn)(liot_http_client_t *,void *,char *,int,unsigned char);
int liot_httpc_new(liot_http_client_t *,http_event_fn,void *);
int liot_httpc_url_parse(char *,liot_httpc_url_s *);
int air_http_option(liot_http_client_t *,int,uintptr_t);
#define liot_httpc_setopt(c,k,v) air_http_option((c),(k),(uintptr_t)(v))
int liot_httpc_getinfo(liot_http_client_t *,int,int *);
int liot_httpc_perform(liot_http_client_t *);
int liot_httpc_release(liot_http_client_t *);
int liot_httpc_stop(liot_http_client_t *);
int liot_httpc_is_running(liot_http_client_t *);
int liot_httpc_user_notify(liot_http_client_t *,int);
