// SPDX-License-Identifier: MIT
/* Reuse the in-memory HTTP exchange, Wi-Fi driver and provisioning lifecycle. */
#define main portal_suite_main
#include "portal_test.c"
#undef main
#undef g_xiaotai_product_policy
#include "xiaotai_product_policy_gen.h"

int main(int argc, char **argv)
{
    assert(argc == 2);
    const xiaotai_product_policy_t *policy = &g_xiaotai_product_policy;
    assert(!strcmp(policy->product_id, argv[1]));
    const bool care = !strcmp(argv[1], "elderly-care");
    const bool bell = !strcmp(argv[1], "doorbell");
    const char *name = care ? "暖心看护" : bell ? "智能门铃" : "小钛";
    const char *prefix = care ? "CareHub-" : bell ? "Doorbell-" : "XiaoTai-";
    const char *subtitle = care ? "连接网络，开启远程看护服务" :
                           bell ? "连接网络，让门铃上线" : "连接网络，让小钛上线";
    const xiaotai_branding_policy_t *brand = &policy->branding;
    assert(!strcmp(brand->display_name, name) && !strcmp(brand->ap_ssid_prefix, prefix));
    assert(!strcmp(brand->bind_base_url, "https://xiaotai.chat"));
    assert(brand->discovery_url && !strcmp(brand->discovery_url, "http://ep-open.tangeopen.com/services"));
    assert(!strcmp(brand->discovery_url, XIAOTAI_PRODUCT_DISCOVERY_URL));
    const xiaotai_network_defaults_t *net = &brand->network_defaults;
    assert(!net->dns_servers && net->dns_server_count == 0U);
    assert(net->has_timezone_offset && net->timezone_offset_min == 480);
    assert(net->ntp_server_count == 2 && !strcmp(net->ntp_servers[0], "ntp.aliyun.com") &&
           !strcmp(net->ntp_servers[1], "pool.ntp.org"));
    char ssid[32], json[512];
    snprintf(ssid, sizeof ssid, "%s0506", prefix);
    snprintf(json, sizeof json, "{\"display_name\":\"%s\",\"portal\":{\"title\":\"%s Wi-Fi 配网\","
             "\"subtitle\":\"%s\",\"footer\":\"支持 2.4 GHz Wi-Fi\"}}", name, name, subtitle);
    network_case(policy, ssid, NULL);
    branding_case(policy, json);
    return 0;
}
