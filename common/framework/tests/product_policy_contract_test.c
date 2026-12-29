// SPDX-License-Identifier: MIT
#include "xiaotai/product_policy.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

static void check_discovery_url(const xiaotai_product_policy_t *zero)
{
    static const char *const urls[] = {
        "https://cloud.example.org/services",
        "http://local.example.org:8080/services",
    };
    assert(zero->branding.discovery_url == NULL);
    for (size_t i = 0; i < sizeof(urls) / sizeof(urls[0]); ++i) {
        xiaotai_product_policy_t policy = *zero;
        policy.branding.discovery_url = urls[i];
        assert(!strcmp(policy.branding.discovery_url, urls[i]));
    }
}

#ifdef __cplusplus
#include <type_traits>
static_assert(std::is_standard_layout_v<xiaotai_product_policy_t>);
static_assert(std::is_trivially_copyable_v<xiaotai_product_policy_t>);
constexpr xiaotai_product_policy_t defaults{};
static_assert(std::is_same_v<decltype(defaults.applications), const char *const *>);
static_assert(std::is_same_v<decltype(defaults.interaction.key_bindings), const xiaotai_key_binding_rule_t *>);
static_assert(std::is_same_v<decltype(defaults.interaction.voice.allowed_intents_mask), uint32_t>);
static_assert(std::is_same_v<decltype(defaults.interaction.voice.forbidden_intents_mask), uint32_t>);
static_assert(defaults.call_policy.answer_mode == XIAOTAI_ANSWER_MANUAL);
static_assert(defaults.call_policy.camera_permit == XIAOTAI_CAMERA_PERMIT_MANUAL_CONFIRM);
static_assert(defaults.interaction.voice.enabled_mode == XIAOTAI_POLICY_DEFAULT);
static_assert(defaults.interaction.voice.force_wake_headless_mode == XIAOTAI_POLICY_DEFAULT);
static_assert(defaults.interaction.voice.allowed_intents_mask == 0U);
static_assert(defaults.ota.headless_policy == XIAOTAI_OTA_HEADLESS_CLOUD_CONFIRMED);
static_assert(std::is_same_v<decltype(defaults.branding.discovery_url), const char *>);
static_assert(defaults.branding.discovery_url == nullptr);

int main()
{
    check_discovery_url(&defaults);
}
#else
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

_Static_assert(XIAOTAI_PRODUCT_POLICY_VERSION == 1U, "version of this contract");
_Static_assert(offsetof(xiaotai_product_policy_t, struct_size) == 0, "size precedes version");
_Static_assert(offsetof(xiaotai_product_policy_t, policy_version) == sizeof(size_t), "version offset");
_Static_assert(XIAOTAI_OTA_HEADLESS_AUTO_IDLE == 1 && XIAOTAI_OTA_HEADLESS_MANUAL_ONLY == 2,
               "stable headless OTA choices");

static void check_defaults(const xiaotai_product_policy_t *p)
{
    assert(!p->struct_size && !p->policy_version);
    assert(!p->product_id && !p->home_app && !p->applications && !p->application_count);
    assert(p->display_content == XIAOTAI_DISPLAY_CONTENT_NONE && p->layout == XIAOTAI_LAYOUT_AUTO);
    assert(p->call_policy.answer_mode == XIAOTAI_ANSWER_MANUAL && !p->call_policy.auto_answer_delay_s);
    assert(p->call_policy.camera_permit == XIAOTAI_CAMERA_PERMIT_MANUAL_CONFIRM);
    assert(p->call_policy.video_mismatch == XIAOTAI_VIDEO_MISMATCH_REJECT);
    assert(p->call_policy.busy_policy == XIAOTAI_BUSY_REJECT && !p->call_policy.resume_room_after_call);
    assert(!p->call_policy.has_ring_timeout_s && !p->call_policy.ring_timeout_s);
    assert(XIAOTAI_DEFAULT_RING_TIMEOUT_S == 30U);
    assert(p->arbitration.policy == XIAOTAI_ARB_POLICY_PHONE);
    assert(COUNT(p->arbitration.priority_rank) == XIAOTAI_ARB_DOMAIN_COUNT);
    for (size_t i = 0; i < XIAOTAI_ARB_DOMAIN_COUNT; ++i) assert(!p->arbitration.priority_rank[i]);

    const xiaotai_interaction_policy_t *input = &p->interaction;
    const xiaotai_key_timings_t *keys = &input->key_timings;
    assert(!keys->debounce_ms && !keys->long_ms && !keys->double_window_ms &&
           !keys->room_ptt_ms && !keys->reprovision_ms);
    assert(!input->key_bindings && !input->key_binding_count);
    assert(input->rescue_key.mode == XIAOTAI_POLICY_DEFAULT && !input->rescue_key.hold_ms);
    assert(input->rescue_key.combo_mode == XIAOTAI_POLICY_DEFAULT && XIAOTAI_DEFAULT_RESCUE_HOLD_MS == 10000U);
    assert(input->voice.enabled_mode == XIAOTAI_POLICY_DEFAULT);
    assert(input->voice.force_wake_headless_mode == XIAOTAI_POLICY_DEFAULT);
    assert(!input->voice.allowed_intents_mask && !input->voice.forbidden_intents_mask);
    assert(!input->voice.custom_skills_passthrough);
    assert(!p->binding.require_local_confirm && !p->binding.has_headless_min_volume_pct);
    assert(XIAOTAI_DEFAULT_HEADLESS_MIN_VOLUME_PCT == 35U);
    assert(p->ota.headless_policy == XIAOTAI_OTA_HEADLESS_CLOUD_CONFIRMED);
    assert(!p->branding.display_name && !p->branding.ap_ssid_prefix && !p->branding.bind_base_url);
    assert(p->branding.discovery_url == NULL);
    assert(!p->branding.portal.title && !p->branding.portal.subtitle && !p->branding.portal.footer);
    const xiaotai_network_defaults_t *net = &p->branding.network_defaults;
    assert(!net->has_timezone_offset && XIAOTAI_DEFAULT_TIMEZONE_OFFSET_MIN == 480);
    assert(!net->dns_servers && !net->dns_server_count && !net->ntp_servers && !net->ntp_server_count);
}

static void check_explicit_overrides(void)
{
    static const char *const empty_servers[] = {NULL};
    static const xiaotai_network_defaults_t net = {
        .has_timezone_offset = true, .timezone_offset_min = -480,
        .dns_servers = empty_servers, .dns_server_count = 0,
        .ntp_servers = empty_servers, .ntp_server_count = 0,
    };
    assert(net.has_timezone_offset && net.timezone_offset_min == -480);
    assert(net.dns_servers != NULL && net.dns_server_count == 0);
    assert(net.ntp_servers != NULL && net.ntp_server_count == 0);

    static const xiaotai_arbitration_policy_t custom = {
        .policy = XIAOTAI_ARB_POLICY_CUSTOM,
        .priority_rank = {[XIAOTAI_ARB_DOMAIN_ROOM] = 2, [XIAOTAI_ARB_DOMAIN_CALL] = 1},
    };
    assert(custom.policy == XIAOTAI_ARB_POLICY_CUSTOM);
    assert(custom.priority_rank[XIAOTAI_ARB_DOMAIN_ROOM] > custom.priority_rank[XIAOTAI_ARB_DOMAIN_CALL]);
    assert(custom.priority_rank[XIAOTAI_ARB_DOMAIN_AI_TALK] == 0);
}

static void check_intent_bits(void)
{
    const uint32_t bits[] = {
        XIAOTAI_VOICE_INTENT_CALL_CONTACT, XIAOTAI_VOICE_INTENT_CALL_ANSWER,
        XIAOTAI_VOICE_INTENT_CALL_REJECT, XIAOTAI_VOICE_INTENT_CALL_HANGUP,
        XIAOTAI_VOICE_INTENT_ROOM_JOIN, XIAOTAI_VOICE_INTENT_ROOM_LEAVE,
        XIAOTAI_VOICE_INTENT_ROOM_CREATE, XIAOTAI_VOICE_INTENT_ROOM_PTT,
        XIAOTAI_VOICE_INTENT_PROVISIONING, XIAOTAI_VOICE_INTENT_FACTORY_RESET,
        XIAOTAI_VOICE_INTENT_VOLUME, XIAOTAI_VOICE_INTENT_AI_TALK,
    };
    uint32_t seen = 0;
    for (size_t i = 0; i < COUNT(bits); ++i) {
        assert(bits[i] && !(bits[i] & (bits[i] - 1U)));
        assert(!(bits[i] & seen));
        seen |= bits[i];
    }
}

static const char *const companion_apps[] = {"companion"};
static const char *const ntp[] = {"ntp.aliyun.com", "pool.ntp.org"};
static const xiaotai_product_policy_t companion = {
    .struct_size = sizeof(xiaotai_product_policy_t), .policy_version = XIAOTAI_PRODUCT_POLICY_VERSION,
    .product_id = "companion", .home_app = "companion",
    .applications = companion_apps, .application_count = COUNT(companion_apps),
    .display_content = XIAOTAI_DISPLAY_CONTENT_FULL, .layout = XIAOTAI_LAYOUT_LARGE,
    .call_policy = {.has_ring_timeout_s = true, .ring_timeout_s = 30},
    .interaction = {.voice = {.enabled_mode = XIAOTAI_POLICY_ENABLED,
                              .allowed_intents_mask = XIAOTAI_VOICE_INTENT_CALL_CONTACT |
                                                      XIAOTAI_VOICE_INTENT_ROOM_JOIN,
                              .forbidden_intents_mask = XIAOTAI_VOICE_INTENT_CALL_HANGUP}},
    .branding = {.display_name = "小钛", .ap_ssid_prefix = "XiaoTai-", .bind_base_url = "https://xiaotai.chat",
                 .portal = {.title = "网络设置", .subtitle = "选择网络", .footer = "保存设置"},
                 .network_defaults = {.has_timezone_offset = true, .timezone_offset_min = 480,
                                      .ntp_servers = ntp, .ntp_server_count = COUNT(ntp)}},
};

static const char *const doorbell_apps[] = {"doorbell"};
static const xiaotai_key_binding_rule_t doorbell_keys[] = {
    {"idle", "aux1", "short", "custom:unlock_door"},
    {"idle", "aux2", "short", "custom:trigger_alarm"},
    {"idle", "main", "double", NULL},
};
static const xiaotai_product_policy_t doorbell = {
    .struct_size = sizeof(xiaotai_product_policy_t), .policy_version = XIAOTAI_PRODUCT_POLICY_VERSION,
    .product_id = "doorbell", .home_app = "doorbell",
    .applications = doorbell_apps, .application_count = COUNT(doorbell_apps),
    .call_policy = {.answer_mode = XIAOTAI_ANSWER_ALWAYS_AUTO, .camera_permit = XIAOTAI_CAMERA_PERMIT_AUTO,
                    .video_mismatch = XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO,
                    .busy_policy = XIAOTAI_BUSY_PREEMPT_BY_PRIORITY, .has_ring_timeout_s = true, .ring_timeout_s = 60},
    .arbitration = {.policy = XIAOTAI_ARB_POLICY_DOORBELL,
                    .priority_rank = {[XIAOTAI_ARB_DOMAIN_ALARM] = 3, [XIAOTAI_ARB_DOMAIN_LIVE_VIEW] = 2,
                                      [XIAOTAI_ARB_DOMAIN_CALL] = 1}},
    .interaction = {.key_bindings = doorbell_keys, .key_binding_count = COUNT(doorbell_keys),
                    .voice = {.enabled_mode = XIAOTAI_POLICY_DISABLED}},
    .binding = {.has_headless_min_volume_pct = true, .headless_min_volume_pct = 0},
    .branding = {.ap_ssid_prefix = "Doorbell-", .network_defaults = {.has_timezone_offset = true,
                                                                     .timezone_offset_min = 0}},
};

static const char *const care_apps[] = {"elderly-care"};
static const xiaotai_product_policy_t care = {
    .struct_size = sizeof(xiaotai_product_policy_t), .policy_version = XIAOTAI_PRODUCT_POLICY_VERSION,
    .product_id = "elderly-care", .home_app = "elderly-care",
    .applications = care_apps, .application_count = COUNT(care_apps),
    .call_policy = {.answer_mode = XIAOTAI_ANSWER_WHITELIST_AUTO, .auto_answer_delay_s = 3,
                    .camera_permit = XIAOTAI_CAMERA_PERMIT_WHITELIST_AUTO,
                    .video_mismatch = XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO,
                    .busy_policy = XIAOTAI_BUSY_PREEMPT_BY_PRIORITY, .has_ring_timeout_s = true, .ring_timeout_s = 45},
    .arbitration = {.policy = XIAOTAI_ARB_POLICY_CARE,
                    .priority_rank = {[XIAOTAI_ARB_DOMAIN_EMERGENCY] = 4, [XIAOTAI_ARB_DOMAIN_CALL] = 3,
                                      [XIAOTAI_ARB_DOMAIN_ROOM] = 2, [XIAOTAI_ARB_DOMAIN_AI_TALK] = 1}},
    .interaction = {.rescue_key = {.mode = XIAOTAI_POLICY_DISABLED},
                    .voice = {.enabled_mode = XIAOTAI_POLICY_ENABLED,
                              .allowed_intents_mask = XIAOTAI_VOICE_INTENT_CALL_HANGUP,
                              .forbidden_intents_mask = XIAOTAI_VOICE_INTENT_FACTORY_RESET,
                              .custom_skills_passthrough = true}},
    .binding = {.has_headless_min_volume_pct = true, .headless_min_volume_pct = 90},
    .ota = {.headless_policy = XIAOTAI_OTA_HEADLESS_AUTO_IDLE},
    .branding = {.ap_ssid_prefix = "CareHub-"},
};

static void check_product(const xiaotai_product_policy_t *p, const char *id, unsigned timeout, const char *prefix)
{
    assert(p->struct_size == sizeof(*p) && p->policy_version == 1U);
    assert(!strcmp(p->product_id, id) && !strcmp(p->home_app, id));
    assert(p->application_count == 1 && !strcmp(p->applications[0], id));
    assert(p->call_policy.has_ring_timeout_s && p->call_policy.ring_timeout_s == timeout);
    const xiaotai_voice_policy_t *voice = &p->interaction.voice;
    assert(!(voice->allowed_intents_mask & voice->forbidden_intents_mask));
    assert(!strcmp(p->branding.ap_ssid_prefix, prefix));
}

int main(void)
{
    xiaotai_product_policy_t zero = {0};
    check_defaults(&zero);
    check_discovery_url(&zero);
    zero = care;
    memset(&zero, 0, sizeof(zero));
    check_defaults(&zero);
    check_explicit_overrides();
    check_intent_bits();

    check_product(&companion, "companion", 30, "XiaoTai-");
    assert(companion.call_policy.answer_mode == XIAOTAI_ANSWER_MANUAL);
    assert(companion.call_policy.camera_permit == XIAOTAI_CAMERA_PERMIT_MANUAL_CONFIRM);
    assert(companion.call_policy.video_mismatch == XIAOTAI_VIDEO_MISMATCH_REJECT);
    assert(companion.call_policy.busy_policy == XIAOTAI_BUSY_REJECT && !companion.call_policy.resume_room_after_call);
    assert(companion.interaction.voice.forbidden_intents_mask & XIAOTAI_VOICE_INTENT_CALL_HANGUP);
    assert(!strcmp(companion.branding.display_name, "小钛"));
    assert(!strcmp(companion.branding.bind_base_url, "https://xiaotai.chat"));
    assert(companion.branding.portal.title && companion.branding.network_defaults.ntp_server_count == 2);

    check_product(&doorbell, "doorbell", 60, "Doorbell-");
    assert(doorbell.call_policy.answer_mode == XIAOTAI_ANSWER_ALWAYS_AUTO && !doorbell.call_policy.auto_answer_delay_s);
    assert(doorbell.call_policy.camera_permit == XIAOTAI_CAMERA_PERMIT_AUTO);
    assert(doorbell.call_policy.video_mismatch == XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO);
    assert(doorbell.call_policy.busy_policy == XIAOTAI_BUSY_PREEMPT_BY_PRIORITY);
    assert(doorbell.arbitration.policy == XIAOTAI_ARB_POLICY_DOORBELL);
    assert(doorbell.arbitration.priority_rank[XIAOTAI_ARB_DOMAIN_ALARM] >
           doorbell.arbitration.priority_rank[XIAOTAI_ARB_DOMAIN_LIVE_VIEW]);
    assert(doorbell.interaction.voice.enabled_mode == XIAOTAI_POLICY_DISABLED);
    const xiaotai_key_binding_rule_t *keys = doorbell.interaction.key_bindings;
    assert(doorbell.interaction.key_binding_count == 3 && !keys[2].action);
    assert(!strcmp(keys[0].key, "aux1") && !strcmp(keys[0].action, "custom:unlock_door"));
    assert(!strcmp(keys[1].key, "aux2") && !strcmp(keys[1].action, "custom:trigger_alarm"));
    assert(doorbell.binding.has_headless_min_volume_pct && !doorbell.binding.headless_min_volume_pct);
    assert(doorbell.branding.network_defaults.has_timezone_offset);
    assert(doorbell.branding.network_defaults.timezone_offset_min == 0);

    check_product(&care, "elderly-care", 45, "CareHub-");
    assert(care.call_policy.answer_mode == XIAOTAI_ANSWER_WHITELIST_AUTO && care.call_policy.auto_answer_delay_s == 3);
    assert(care.call_policy.camera_permit == XIAOTAI_CAMERA_PERMIT_WHITELIST_AUTO);
    assert(care.call_policy.video_mismatch == XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO);
    assert(care.call_policy.busy_policy == XIAOTAI_BUSY_PREEMPT_BY_PRIORITY);
    assert(care.arbitration.policy == XIAOTAI_ARB_POLICY_CARE);
    assert(care.arbitration.priority_rank[XIAOTAI_ARB_DOMAIN_EMERGENCY] >
           care.arbitration.priority_rank[XIAOTAI_ARB_DOMAIN_CALL]);
    assert(care.interaction.voice.allowed_intents_mask & XIAOTAI_VOICE_INTENT_CALL_HANGUP);
    assert(care.interaction.voice.custom_skills_passthrough);
    assert(care.interaction.rescue_key.mode == XIAOTAI_POLICY_DISABLED);
    assert(care.binding.has_headless_min_volume_pct && care.binding.headless_min_volume_pct == 90);
    assert(care.ota.headless_policy == XIAOTAI_OTA_HEADLESS_AUTO_IDLE);
    return 0;
}
#endif
