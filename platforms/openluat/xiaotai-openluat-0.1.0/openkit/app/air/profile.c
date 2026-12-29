/* Adapted from HM Pro v1.0.3 video/tirtc_video.c. See hm/LICENSE. */
#include "tirtc_video.h"
#include "device_metadata.h"
#include "tirtc_video_format.h"
#include "media_profile.h"
#define DEVICE_AUDIO_TX_ADDITIONAL ",\"alaw\""
#define DEVICE_CALL_ASPECT_RATIO "1.3333333333333333"
#define VOIP_ASPECT_RATIO "1.0"
#define VOIP_SCREEN_WIDTH TIRTC_VIDEO_STRINGIFY(AIR_WX_DOWN_W)
#define VOIP_SCREEN_HEIGHT TIRTC_VIDEO_STRINGIFY(AIR_WX_DOWN_H)
const char *tirtc_video_profile_json(void)
{
    return "{\"hardware\":{\"chip_model\":\"" TIRTC_DEVICE_CHIP_MODEL
      "\",\"board_model\":\"" TIRTC_DEVICE_BOARD_MODEL "\"},"
      "\"firmware_version\":\"" TIRTC_DEVICE_APP_VERSION "\","
#if TIRTC_DEV_OPUS_ENABLE
      "\"profiles\":{\"call\":{\"up_audio_mt\":[\"opus\"" DEVICE_AUDIO_TX_ADDITIONAL "],\"down_audio_mt\":[\"opus\",\"alaw\"],"
      "\"up_video_mt\":[\"mjpeg\"],\"down_video_mt\":[\"mjpeg\"],\"audio_rate\":16000,\"audio_channels\":1,"
#else
      "\"profiles\":{\"call\":{\"up_audio_mt\":[\"alaw\"],\"down_audio_mt\":[\"alaw\"],"
      "\"up_video_mt\":[\"mjpeg\"],\"down_video_mt\":[\"mjpeg\"],\"audio_rate\":8000,\"audio_channels\":1,"
#endif
      "\"camera_rotation\":0,\"hor_mirror\":false,\"vert_mirror\":false,\"no_video\":false,\"aspect_ratio\":" DEVICE_CALL_ASPECT_RATIO ",\"object_fit\":\"contain\"},"
      "\"stream\":{\"up_audio_mt\":[\"alaw\"],\"down_audio_mt\":[\"alaw\"],"
      "\"up_audio_streamid\":10,\"up_video_streamid\":" AIR_WEB_VIDEO_TEXT ",\"down_audio_streamid\":14,"
      "\"up_video_mt\":[\"mjpeg\"],\"down_video_mt\":[],\"audio_rate\":8000,\"audio_channels\":1,"
      "\"camera_rotation\":" AIR_STREAM_ROTATION ",\"hor_mirror\":false,\"vert_mirror\":false,\"no_video\":false,\"aspect_ratio\":1.3333333333333333,\"object_fit\":\"contain\"},"
      "\"voip\":{\"screen_width\":" VOIP_SCREEN_WIDTH ",\"screen_height\":" VOIP_SCREEN_HEIGHT ",\"up_video_mt\":\"mjpeg\",\"down_video_mt\":\"mjpeg\","
      "\"down_audio_mt\":\"alaw\",\"audio_rate\":8000,\"audio_channels\":1,\"camera_rotation\":0,\"down_video_rotation\":1,"
      "\"hor_mirror\":false,\"vert_mirror\":false,\"no_video\":false,\"aspect_ratio\":" VOIP_ASPECT_RATIO ",\"object_fit\":\"contain\","
      "\"video_res_mode\":\"fill_screen\",\"calling_timeout_sec\":45}}}";
}
