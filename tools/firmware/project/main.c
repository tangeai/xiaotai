// SPDX-License-Identifier: MIT
/* Assemble the selected board, framework modules and product startup. */
#include <stdio.h>
#include "xiaotai_product_config.h"
#include "xiaotai/framework.h"
#ifdef ESP_PLATFORM
#include "xiaotai/hal.h"
#endif
#if XIAOTAI_ENABLE_CALL || XIAOTAI_ENABLE_WECHAT || XIAOTAI_ENABLE_VIDEO_CALL
#include "xiaotai/call.h"
#endif
#if XIAOTAI_ENABLE_WECHAT
#include "xiaotai/contacts.h"
#endif
#if XIAOTAI_ENABLE_AI_TALK
#include "xiaotai/ai_chat.h"
#endif
#if XIAOTAI_ENABLE_ROOM
#include "xiaotai/intercom.h"
#endif

#if XIAOTAI_ENABLE_DISPLAY
#include "xiaotai_frame_sink.h"
#endif

static xiaotai_err_t start_product(void)
{
    uint32_t available = XIAOTAI_PRODUCT_NEEDS_MASK;
#ifdef ESP_PLATFORM
    xiaotai_err_t hal = xiaotai_hal_init();
    if (hal != XIAOTAI_OK) return hal;
    available = xiaotai_hal_needs();
    if ((available & XIAOTAI_PRODUCT_NEEDS_MASK) != XIAOTAI_PRODUCT_NEEDS_MASK)
        return XIAOTAI_ERR_INVALID_STATE;
#endif
    static const xiaotai_module_t *modules[3];
    size_t count = 0;
#if XIAOTAI_ENABLE_CALL || XIAOTAI_ENABLE_WECHAT || XIAOTAI_ENABLE_VIDEO_CALL
    modules[count++] = xiaotai_call_module();
#endif
#if XIAOTAI_ENABLE_WECHAT
    static xiaotai_contacts_t book;
    static xiaotai_contact_t storage[8];
    if (xiaotai_contacts_init(&book, storage, 8) != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_STATE;
#endif
#if XIAOTAI_ENABLE_AI_TALK
    modules[count++] = xiaotai_ai_chat_module();
#endif
#if XIAOTAI_ENABLE_ROOM
    modules[count++] = xiaotai_intercom_module();
#endif
    static const xiaotai_application_t apps[] = {XIAOTAI_PRODUCT_APPS};
    static const xiaotai_application_t *entries[sizeof(apps) / sizeof(apps[0])];
    const size_t length = sizeof(entries) / sizeof(entries[0]);
    for (size_t i = 0; i < length; ++i) entries[i] = &apps[i];
    const xiaotai_framework_config_t config = {
        .modules = modules, .module_count = count, .applications = entries, .application_count = length,
        .home = XIAOTAI_PRODUCT_HOME, .available_needs = available, .reserve_owner_terminal = true,
    };
    xiaotai_err_t err = xiaotai_framework_start(&config);
    if (err != XIAOTAI_OK) return err;
#ifndef ESP_PLATFORM
    printf("home=%s profile=%s features=%s\n", xiaotai_app_home(), XIAOTAI_PRODUCT_INTERACTION,
           XIAOTAI_PRODUCT_FEATURES);
#endif
#if XIAOTAI_ENABLE_DISPLAY
    return xiaotai_home_start(&xiaotai_frame_sink);
#else
    return XIAOTAI_OK;
#endif
}

#ifdef ESP_PLATFORM
void app_main(void)
{
    printf("product start: %d\n", (int)start_product());
}
#else
int main(void)
{
    xiaotai_err_t err = start_product();
    if (err != XIAOTAI_OK) fprintf(stderr, "product start failed: %d\n", (int)err);
    xiaotai_framework_reset();
    return err == XIAOTAI_OK ? 0 : 1;
}
#endif
