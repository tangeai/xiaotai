// SPDX-License-Identifier: MIT
#include "xiaotai/ui_contract.h"

#ifdef __cplusplus
#define CHECK static_assert
#else
#define CHECK _Static_assert
#endif
#define OFFSET(type, field, pos) CHECK(offsetof(type, field) == (pos), #type "." #field)

CHECK(sizeof(((xiaotai_ui_video_view_t *)0)->duplex_mask) == 2, "nine concurrent video pairs");
CHECK(sizeof(xiaotai_ui_video_view_t) == 6, "video view layout");
OFFSET(xiaotai_ui_video_view_t, up_mask, 0);
OFFSET(xiaotai_ui_video_view_t, down_mask, 1);
OFFSET(xiaotai_ui_video_view_t, duplex_mask, 2);
OFFSET(xiaotai_ui_video_view_t, up_video, 4);
OFFSET(xiaotai_ui_video_view_t, down_video, 5);

typedef xiaotai_ui_call_t Call;
typedef xiaotai_ui_contact_t Contact;
typedef xiaotai_ui_wechat_contact_t Wechat;

OFFSET(Contact, online_known, 0);
OFFSET(Contact, online, 1);
OFFSET(Contact, name, 2);
OFFSET(Contact, video_dir, 67);
CHECK(sizeof(Contact) == 68, "device contact direction byte");
OFFSET(Wechat, video_capable, 0);
OFFSET(Wechat, reserved, 1);
OFFSET(Wechat, name, 4);
CHECK(sizeof(Wechat) == 69 && XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX == 0,
      "first reserved byte carries the available direction");
OFFSET(Call, generation, 0);
OFFSET(Call, talking_s, 8);
OFFSET(Call, busy_rejects, 12);
OFFSET(Call, state, 16);
OFFSET(Call, end_reason, 17);
OFFSET(Call, second_reason, 18);
OFFSET(Call, incoming, 19);
OFFSET(Call, ringing, 20);
OFFSET(Call, video, 21);
OFFSET(Call, previous_released, 22);
OFFSET(Call, cloud_connected, 23);
OFFSET(Call, media_ready, 24);
OFFSET(Call, peer, 25);
OFFSET(Call, video_dir, 90);
#ifdef __cplusplus
CHECK(sizeof(Call) == (alignof(uint64_t) == 8 ? 96 : 92), "reuse tail padding");
#else
CHECK(sizeof(Call) == (_Alignof(uint64_t) == 8 ? 96 : 92), "reuse tail padding");
#endif
CHECK(XIAOTAI_UI_CALL_VIDEO_NONE == 0 && XIAOTAI_UI_CALL_VIDEO_SENDONLY == 1 &&
      XIAOTAI_UI_CALL_VIDEO_SENDRECV == 2 && XIAOTAI_UI_CALL_VIDEO_RECVONLY == 3,
      "only 1..3 offer video, zero and unknown directions never authorize video");

#ifdef __cplusplus
static_assert(Contact{}.video_dir == XIAOTAI_UI_CALL_VIDEO_NONE);
static_assert(Wechat{}.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] == XIAOTAI_UI_CALL_VIDEO_NONE);
static_assert(Call{}.video_dir == XIAOTAI_UI_CALL_VIDEO_NONE);
#endif
