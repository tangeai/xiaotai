// SPDX-License-Identifier: MIT
/* Network and transport assembly. This layer owns the address monitor,
 * backend selection, and all wire-level configuration. */
#include "xiaotai/terminal_runtime.h"
#include "xiaotai/terminal_link.h"
#include "xiaotai/rtc_tirtc.h"
#include "xiaotai/net.h"
#include "xiaotai/net_managed.h"
#include "xiaotai/port/wifi.h"
#include "xiaotai/at.h"
#include "xiaotai_product_config.h"

static bool configured, running;
/* Static lifetime is required if the backend never confirms shutdown. */
enum { DOWNLINK_SLOTS=3 };
static uint8_t pictures[DOWNLINK_SLOTS * XIAOTAI_RTC_TIRTC_VIDEO_FRAME_MAX];
_Static_assert(DOWNLINK_SLOTS <= XIAOTAI_RTC_TIRTC_VIDEO_SLOTS_MAX,"transport pool is too small");
static const XtConnectivity wireless={
    .snapshot=xt_wifi_snapshot,.is_saved=xt_wifi_is_saved,.scan=xt_wifi_request_scan,
    .connect=xt_wifi_request_connect,.saved=xt_wifi_request_saved,.forget=xt_wifi_request_forget
};

const XtConnectivity *xt_service_wifi(void) { return &wireless; }

const xiaotai_module_t *xt_service_module(void)
{
    static const xiaotai_module_t network={.name="net",.needs=XIAOTAI_NEED_NETWORK,
        .init=xiaotai_engine_net_init,.start=xiaotai_engine_net_start};
    return &network;
}
int xt_service_start(const xiaotai_entry_options_t *options, size_t max_video_bytes)
{
    if (max_video_bytes>XIAOTAI_RTC_TIRTC_VIDEO_FRAME_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    const XtCloudConfig cloud={
        .discovery_url="https://ep-open.tangeopen.com/services",
        .chip=XIAOTAI_BOARD_TARGET,.board=XIAOTAI_BOARD_MODEL,
        .version=XIAOTAI_FIRMWARE_VERSION,
        .camera_rotation=0,.screen_width=320,.screen_height=240
    };
    int rc=xt_cloud_start(&cloud);
    if (rc) return rc;
    const xiaotai_rtc_tirtc_config_t rtc={
        .opus_16k=true,.accept_inbound=true,
        .video_pool=max_video_bytes?(xiaotai_rtc_tirtc_video_pool_t){pictures,DOWNLINK_SLOTS,(uint32_t)max_video_bytes}
                                   :(xiaotai_rtc_tirtc_video_pool_t){0}
    };
    const XtLinkConfig link={.backend=xiaotai_rtc_tirtc(&rtc),.registration=options->registration};
    rc=xt_link_start(&link);
    if (!rc && !options->offline) {
        rc=xt_managed_station_configure(options->fingerprint);
        configured=rc==0;
        if (rc) (void)xt_link_stop(); /* No login before station configuration. */
    }
    if (rc) xt_cloud_stop();
    return rc;
}

int xt_service_enable_station(const xiaotai_entry_options_t *options)
{
    if (!configured || options->probe) return 0;
    const XtNetworkOptions station={
        .interface_name=options->interface_name,.state_directory=options->state_dir,
        .run_directory=options->run_dir
    };
    int rc=xt_wifi_start(&station);
    running=rc==0;
    return rc;
}

uint32_t xt_service_poll(bool online, bool active)
{
    if (!running) return 0;
    XtNetworkSnapshot net;
    if (!xt_wifi_snapshot(&net))
        xt_managed_station_update(net.current_ssid,net.has_ip?net.ipv4:NULL);
    xiaotai_net_status_t address;
    xiaotai_net_status(&address);
    xt_wifi_report_runtime(online,active);
    return address.generation;
}

void xt_service_quiesce(void)
{
    if (running) xt_wifi_stop();
    running=false;
    if (configured) {
        xt_managed_station_detach();
        xiaotai_net_reset();
    }
}
void xt_service_reset(void)
{
    if (configured) xiaotai_at_reset();
    configured=false;
}
int xt_service_stop(void)
{
    int rc=xt_link_stop();
    xt_cloud_stop();
    return rc;
}
