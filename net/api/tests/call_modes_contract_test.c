// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_service.h"

#ifdef __cplusplus
#define CHECK static_assert
#else
#define CHECK _Static_assert
#endif
#define OFFSET(type, field, pos) CHECK(offsetof(type, field) == (pos), #type "." #field)

CHECK(XIAOTAI_CLOUD_SERVICE_CODEC_H265 == 7, "H265 appended");
CHECK(XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H264 == 1 && XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_MJPEG == 2 &&
      XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H265 == 4 && XIAOTAI_CLOUD_SERVICE_VIDEO_BITS_ALL == 7,
      "video membership bits");
#ifdef __cplusplus
constexpr bool check_video_sets()
{
    constexpr uint8_t legacy[] = {0, 0, 0, 1, 2, 3, 3, 4};
    for (unsigned i = 0; i < 256; ++i) {
        const unsigned expected = i < 8 ? legacy[i] : (i > 0x80 && i <= 0x87 ? i - 0x80 : 0);
        if (xiaotai_cloud_service_video_bits((uint8_t)i) != expected)
            return false;
    }
    for (unsigned bits = 1; bits <= 7; ++bits)
        if (XIAOTAI_CLOUD_SERVICE_VIDEO_SET(bits) != (0x80U | bits))
            return false;
    return true;
}
static_assert(check_video_sets());
#endif

typedef xiaotai_cloud_service_contact Contact;
typedef xiaotai_cloud_service_wechat_entry Wechat;
typedef xiaotai_cloud_service_call_signal Call;
typedef xiaotai_cloud_service_voip_signal Voip;
typedef xiaotai_cloud_service_peer_video Peer;

CHECK(sizeof(struct xiaotai_cloud_service_peer_video) == 2 && sizeof(Peer) == 2,
      "named pair of peer codec codes");
OFFSET(Peer, up_video, 0);
OFFSET(Peer, down_video, 1);
OFFSET(Contact, source, 0);
OFFSET(Contact, id, 4);
OFFSET(Contact, name, 69);
OFFSET(Contact, number, 134);
OFFSET(Contact, online_known, 155);
OFFSET(Contact, online, 156);
OFFSET(Contact, peer_video, 157);
OFFSET(Wechat, ref, 0);
OFFSET(Wechat, name, 16);
OFFSET(Wechat, video_capable, 81);
OFFSET(Wechat, peer_video, 82);
OFFSET(Wechat, bridge_up, 84);
OFFSET(Wechat, bridge_down, 85);
CHECK(sizeof(Wechat) == 88, "bridge pair and trailing padding");
OFFSET(Call, online_generation, 0);
OFFSET(Call, kind, 8);
OFFSET(Call, room_id, 12);
OFFSET(Call, caller_id, 76);
OFFSET(Call, video, 141);
OFFSET(Call, peer_video, 142);
OFFSET(Call, video_dir, 144);
OFFSET(Voip, online_gen, 0);
OFFSET(Voip, attempt, 8);
OFFSET(Voip, ref, 16);
OFFSET(Voip, kind, 32);
OFFSET(Voip, video, 33);
OFFSET(Voip, name, 34);
OFFSET(Voip, peer_video, 99);
OFFSET(Voip, video_dir, 101);
OFFSET(Voip, bridge_up, 102);
OFFSET(Voip, bridge_down, 103);
CHECK(sizeof(Voip) == 104, "bridge pair ends the invitation");
CHECK(XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN == 0 && XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO == 0,
      "missing or unknown WeChat room type is audio only");
CHECK(XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY == 1 && XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV == 2 &&
      XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY == 3,
      "preserve video direction IDs for SENDONLY, SENDRECV and RECVONLY");

#ifdef __cplusplus
// Absent video declaration defaults to audio and absent codecs grant no direction.
constexpr Voip undeclared = {};
static_assert(!undeclared.video && undeclared.video_dir == XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO);
static_assert(!Call{}.video && Call{}.video_dir == XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO);
static_assert(Wechat{}.bridge_up == XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN &&
              Wechat{}.bridge_down == XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN &&
              undeclared.bridge_up == XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN &&
              undeclared.bridge_down == XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN);
static_assert(Contact{}.peer_video.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN &&
              Wechat{}.peer_video.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN);
#endif
