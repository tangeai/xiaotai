// SPDX-License-Identifier: MIT
#pragma once
/* Host double for the two embedded transport versions. Only entries exercised
 * by the terminal adapter are modeled. The device build uses the vendor SDK. */
#include <stddef.h>
#include <stdint.h>

enum {
    TIRTC_EVENT_SYS_STARTED, TIRTC_EVENT_SYS_STOPPED,
    TIRTC_AUDIO_MIN = 1, TIRTC_AUDIO_PCM = 1, TIRTC_AUDIO_ALAW = 2,
    TIRTC_AUDIO_OPUS = 4, TIRTC_AUDIO_MAX = 64, TIRTC_VIDEO_JPEG = 65,
    TIRTC_FRAME_FLAG_KEY_FRAME = 1, TIRTC_AUDIOSAMPLE_8K16B1C = 0,
    TIRTC_AUDIOSAMPLE_16K16B1C = 1, TIRTC_NETCONN_4G = 1,
    TIRTC_E_NOT_INITIALIZED = -40001, TIRTC_E_INVALID_HANDLE = -40002,
    TIRTC_E_INVALID_PARAMETER = -40003, TIRTC_E_TIMEOUTED = -40005,
    TIRTC_E_BUSY = -40006, TIRTC_E_CONN_REMOTECLOSE = -40008,
    TIRTC_E_LACK_OF_RESOURCE = -40010, TIRTC_E_SERVER_ERROR = -40012,
    TIRTC_E_INTERNAL_ERROR = -40013, TIRTC_E_HTTP_TIMEOUT = -2, TIRTC_E_HTTP_RESET = -3,
    TIRTC_E_HTTP_PEER_CLOSED = -4, TIRTC_E_HTTP_RESOLVE = -5, TIRTC_E_HTTP_CONNECT = -6,
    TIRTC_E_HTTP_SSL = -7, TIRTC_E_HTTP_GENERIC = -8, TIRTC_E_HTTP_SERVER_DOWN = -11,
    TIRTC_E_HTTP_SOCKET = -13,
};
typedef enum {
    TIRTC_OPT_SERVICE_ENDPOINT = 1, TIRTC_OPT_DEVICE_SECRET_KEY, TIRTC_OPT_MAX_CONNECTIONS,
    TIRTC_OPT_NETWORK_TYPE, TIRTC_OPT_ICCID, TIRTC_OPT_RESTRICTED_NETWORK = 7,
    TIRTC_OPT_MAX_SEND_BUFFER, TIRTC_OPT_CLIENT_ID = 11
} TIRTCOPTION;
typedef struct test_link *tirtc_conn_t;
typedef struct {
    uint8_t stream_id, media, flags, reserved;
    uint32_t ts, length;
} TIRTCFRAMEINFO;
typedef void (*test_packet_t)(tirtc_conn_t, const TIRTCFRAMEINFO *, void *);
typedef struct {
    void (*on_event)(int, const void *, int);
    void (*on_conn_accepted)(tirtc_conn_t);
    void (*on_conn_error)(tirtc_conn_t, int);
    void (*on_disconnected)(tirtc_conn_t);
    test_packet_t on_audio, on_video, on_message;
    void (*on_command)(tirtc_conn_t, uint32_t, const void *, uint32_t);
    void (*on_request_key_frame)(tirtc_conn_t, uint8_t);
    int (*on_subscribe_video)(tirtc_conn_t, uint8_t);
    void (*on_unsubscribe_video)(tirtc_conn_t, uint8_t);
    int (*on_subscribe_audio)(tirtc_conn_t, uint8_t);
    void (*on_unsubscribe_audio)(tirtc_conn_t, uint8_t);
    void (*on_update_bitrate)(tirtc_conn_t, uint8_t, uint32_t);
    void (*unused)(void);
} TIRTCCALLBACKS;

const char *TiRtcGetBuildInfo(void);
const char *TiRtcGetVersion(void);
const char *TiRtcGetErrorStr(int);
void TiRtcLogSetLevel(int);
void TiRtcLogSetCallback(void (*)(const char *, uint32_t));
int TiRtcSetOption(TIRTCOPTION, const void *, uint32_t);
int TiRtcInit(void);
int TiRtcStart(const char *, const TIRTCCALLBACKS *);
int TiRtcStop(void);
void TiRtcUninit(void);
typedef void (*TIRTCCONNECTCALLBACK)(int, tirtc_conn_t, void *);
int TiRtcConnect(const char *, const char *, TIRTCCONNECTCALLBACK, void *);
int TiRtcWhipConnect(const char *, const char *, TIRTCCONNECTCALLBACK, void *);
int TiRtcDisconnect(tirtc_conn_t);
int TiRtcServiceRequest(const char *, const char *, const char *, void (*)(const char *, void *), void *);
int TiRtcSendCommand(tirtc_conn_t, uint32_t, const void *, uint32_t);
int TiRtcSendAudioStream(tirtc_conn_t, const TIRTCFRAMEINFO *, const void *);
int TiRtcSubscribeAudio(tirtc_conn_t, uint8_t);
size_t TiRtcGetSendBufferUsed(tirtc_conn_t);
int TiRtcSendVideoStream(tirtc_conn_t, const TIRTCFRAMEINFO *, const void *);
int TiRtcSubscribeVideo(tirtc_conn_t, uint8_t);
int TiRtcUnsubscribeVideo(tirtc_conn_t, uint8_t);
