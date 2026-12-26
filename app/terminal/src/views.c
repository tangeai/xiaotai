// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/terminal_assembly.h"
#include "xiaotai_product_config.h"
#include "terminal_product.h"

static const char *const dependencies[] = {"terminal", NULL};
static const xiaotai_application_t home = {
    .name = XIAOTAI_PRODUCT_HOME, .modules = dependencies,
    .needs = XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY,
};
static const xiaotai_application_t communication = {
    .name = "voice_intercom", .modules = dependencies,
    .needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT,
};
#if XT_ENABLE_RECORDER
static const xiaotai_application_t capture = {
    .name = "recorder", .modules = dependencies,
    .needs = XIAOTAI_NEED_TOUCH | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_PCM_IN,
};
#endif
static const xiaotai_application_t *const applications[] = {
    &home, &communication,
#if XT_ENABLE_RECORDER
    &capture,
#endif
};

static void present(xiaotai_terminal_actor_t actor)
{
    const char *name = actor == XT_IDLE || actor == XT_AI ? home.name : communication.name;
#if XT_ENABLE_RECORDER
    if (actor == XT_RECORDER) name = capture.name;
#endif
    (void)xiaotai_app_switch(name);
}

const xiaotai_terminal_views_t xiaotai_terminal_views = {
    .apps = applications, .count = sizeof(applications) / sizeof(applications[0]), .present = present,
};
