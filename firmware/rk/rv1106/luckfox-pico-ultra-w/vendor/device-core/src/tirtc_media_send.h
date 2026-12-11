#ifndef TIRTC_MEDIA_SEND_H
#define TIRTC_MEDIA_SEND_H
#include "device_adapter.h"
#include <tirtc/tiRTC.h>
/* The core's standalone fixtures and other products need no privacy extension.
 * The target product links device_adapter.c, which always supplies these. */
extern int device_media_privacy_begin(DeviceMediaSource *,int,DeviceMediaPacket *) __attribute__((weak));
extern void device_media_privacy_end(void) __attribute__((weak));
#define DEVICE_DEFINE_SEND(name,video,send_function) \
static inline int name##_traced(DeviceMediaSource *source,tirtc_conn_t conn,TIRTCFRAMEINFO *frame,const void *data,int *attempted) { \
    if(attempted)*attempted=0; \
    DeviceMediaPacket packet={data,frame->length,0,!!(frame->flags&TIRTC_FRAME_FLAG_KEY_FRAME)}; \
    int guarded=device_media_privacy_begin && device_media_privacy_end; \
    int decision=guarded?device_media_privacy_begin(source,video,&packet):1; \
    int result=0; \
    if(decision>0) { \
        frame->length=(uint32_t)packet.length; \
        if(video)frame->flags=packet.key_frame?TIRTC_FRAME_FLAG_KEY_FRAME:0; \
        if(attempted)*attempted=1; \
        result=send_function(conn,frame,packet.data); \
    } \
    if(guarded)device_media_privacy_end(); \
    return result; \
} \
static inline int name(DeviceMediaSource *source,tirtc_conn_t conn,TIRTCFRAMEINFO *frame,const void *data) { \
    return name##_traced(source,conn,frame,data,NULL); \
}
DEVICE_DEFINE_SEND(device_tirtc_send_audio,0,TiRtcSendAudioStream)
DEVICE_DEFINE_SEND(device_tirtc_send_video,1,TiRtcSendVideoStream)
#undef DEVICE_DEFINE_SEND
#endif
