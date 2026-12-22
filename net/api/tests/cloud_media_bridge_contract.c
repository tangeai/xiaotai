// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_media_bridge.h"

typedef xiaotai_cloud_media_bridge_options Options;
typedef xiaotai_err_t (*Bind)(xiaotai_cloud_service_session *, uint64_t, const Options *,
                              xiaotai_frame_sink_t *);

_Static_assert(_Generic(&xiaotai_cloud_media_bridge_bind, Bind: 1, default: 0), "Binding signature");
_Static_assert(_Generic(((Options *)0)->downlink, xiaotai_frame_sink_t: 1, default: 0),
               "Downlink accepts the standard frame sink");
_Static_assert(_Generic(&xiaotai_media_submit, xiaotai_frame_sink_t: 1, default: 0),
               "Downlink can feed the media pipeline directly");
_Static_assert(_Generic(&xiaotai_media_take,
                        xiaotai_frame_result_t (*)(uint64_t, xiaotai_frame_kind_t, xiaotai_frame_sink_t): 1,
                        default: 0), "Uplink passes a sink directly to take");
