// SPDX-License-Identifier: MIT
#pragma once
/* Thin host fake of the official TiRTC 2.6.3 header: only the names the
 * backend uses, with the official values, so net/rtc/tirtc/src/rtc_tirtc.c
 * builds and runs on the host without the package. Not the SDK; never
 * shipped to a board (the ESP-IDF build takes the official header). */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TIRTC_VERSION_MAJOR 2
#define TIRTC_VERSION_MINOR 6
#define TIRTC_VERSION_PATCH 3

#define TIRTC_E_NOT_INITIALIZED -40001
#define TIRTC_E_INVALID_HANDLE -40002
#define TIRTC_E_INVALID_PARAMETER -40003
#define TIRTC_E_INVALID_LICENSE -40004
#define TIRTC_E_TIMEOUTED -40005
#define TIRTC_E_BUSY -40006
#define TIRTC_E_CONN_TIMEOUTCLOSE -40007
#define TIRTC_E_CONN_REMOTECLOSE -40008
#define TIRTC_E_CONN_OTHER_ERROR -40009
#define TIRTC_E_LACK_OF_RESOURCE -40010
#define TIRTC_E_CACHE_EXPIRED -40011
#define TIRTC_E_SERVER_ERROR -40012
#define TIRTC_E_INTERNAL_ERROR -40013
#define TIRTC_E_NO_SECRET_KEY -40014
#define TIRTC_E_UNEXPECTED_RESPONSE -40015
#define TIRTC_E_HTTP_TIMEOUT -2
#define TIRTC_E_HTTP_NOMEM -14

typedef struct _tirtc_conn *tirtc_conn_t;

typedef enum TIRTCOPTION {
    TIRTC_OPT_SERVICE_ENDPOINT = 1,
    TIRTC_OPT_DEVICE_SECRET_KEY,
    TIRTC_OPT_MAX_CONNECTIONS,
    TIRTC_OPT_MAX_SEND_BUFFER = 8,
    TIRTC_OPT_CLIENT_ID = 12,
} TIRTCOPTION;

typedef enum TIRTCMEDIA {
    TIRTC_MEDIA_MESSAGE = 0,
    TIRTC_AUDIO_PCM = 1,
    TIRTC_AUDIO_ALAW = 2,
    TIRTC_AUDIO_AAC = 3,
    TIRTC_AUDIO_OPUS = 4,
    TIRTC_VIDEO_JPEG = 65,
    TIRTC_VIDEO_H264 = 66,
} TIRTCMEDIA;

typedef enum {
    TIRTC_AUDIOSAMPLE_8K16B1C = 0,
    TIRTC_AUDIOSAMPLE_16K16B1C,
} TIRTCAUDIOSAMPLE;

typedef struct TIRTCFRAMEINFO {
    uint8_t stream_id;
    uint8_t media;
    uint8_t flags;
    uint8_t reserved;
    uint32_t ts;
    uint32_t length;
} TIRTCFRAMEINFO;

#define TIRTC_FRAME_FLAG_KEY_FRAME 0x01
#define TIRTC_IS_KEY_FRAME(flags) ((flags) & TIRTC_FRAME_FLAG_KEY_FRAME)

typedef enum {
    TIRTC_EVENT_SYS_STARTED,
    TIRTC_EVENT_SYS_STOPPED,
    TIRTC_EVENT_ACCESS_HIJACKING,
} TIRTCSYSEVENT;

typedef struct TIRTCCALLBACKS {
    void (*on_event)(int event, const void *data, int len);
    void (*on_conn_accepted)(tirtc_conn_t hconn);
    void (*on_conn_error)(tirtc_conn_t hconn, int error);
    void (*on_disconnected)(tirtc_conn_t hconn);
    void (*on_audio)(tirtc_conn_t hconn, const TIRTCFRAMEINFO *pFi, void *data);
    void (*on_video)(tirtc_conn_t hconn, const TIRTCFRAMEINFO *pFi, void *data);
    void (*on_message)(tirtc_conn_t hconn, const TIRTCFRAMEINFO *pFi, void *data);
    int (*on_subscribe_video)(tirtc_conn_t, uint8_t);
    int (*on_subscribe_audio)(tirtc_conn_t, uint8_t);
    void (*on_unsubscribe_video)(tirtc_conn_t, uint8_t);
    void (*on_unsubscribe_audio)(tirtc_conn_t, uint8_t);
    void (*on_command)(tirtc_conn_t hconn, uint32_t cmdw, const void *data, uint32_t len);
    void (*on_request_key_frame)(tirtc_conn_t hconn, uint8_t stream_id);
} TIRTCCALLBACKS;

typedef void (*TIRTCCONNECTCALLBACK)(int error, tirtc_conn_t hconn, void *user_data);
typedef void (*TIRTCLOGCALLBACK)(const char *log, uint32_t length);

const char *TiRtcGetVersion(void);
void TiRtcLogSetLevel(int level);
void TiRtcLogSetCallback(TIRTCLOGCALLBACK cb);
int TiRtcInit(void);
void TiRtcUninit(void);
int TiRtcSetOption(TIRTCOPTION opt, const void *data, uint32_t len);
int TiRtcStart(const char *deviceId, const TIRTCCALLBACKS *cbs);
int TiRtcStop(void);
int TiRtcConnect(const char *remote_id, const char *token, TIRTCCONNECTCALLBACK cb, void *user_data);
int TiRtcDisconnect(tirtc_conn_t hconn);
int TiRtcSendMessageStream(tirtc_conn_t hconn, const TIRTCFRAMEINFO *pFi, const void *frame);
int TiRtcSendAudioStream(tirtc_conn_t hconn, const TIRTCFRAMEINFO *pFi, const void *frame);
int TiRtcSendVideoStream(tirtc_conn_t hconn, const TIRTCFRAMEINFO *pFi, const void *frame);
int TiRtcRequestKeyFrame(tirtc_conn_t hconn, uint8_t stream_id);
int TiRtcWhipConnect(const char *service_desc, const char *token, TIRTCCONNECTCALLBACK cb, void *user_data);
int TiRtcSendCommand(tirtc_conn_t hconn, uint32_t cmdw, const void *data, uint32_t length);
int TiRtcSubscribeVideo(tirtc_conn_t, uint8_t);
int TiRtcUnsubscribeVideo(tirtc_conn_t, uint8_t);
int TiRtcServiceRequest(const char *, const char *, const char *, void (*)(const char *, void *), void *);
int TiRtcSubscribeAudio(tirtc_conn_t hconn, uint8_t stream_id);
int TiRtcUnsubscribeAudio(tirtc_conn_t hconn, uint8_t stream_id);

#ifdef __cplusplus
}
#endif
