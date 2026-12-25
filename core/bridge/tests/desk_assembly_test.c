// SPDX-License-Identifier: MIT
/* The desk business through xiaotai/desk_assembly.h alone, as a front end sees
 * it: a refused start changes nothing, what the business says and sends reaches
 * the front end, a running desk refuses a second start, and after a reset it
 * starts again. */
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/desk_assembly.h"
#include "xiaotai/framework.h"
#include "xiaotai/needs.h"
#include "xiaotai/port/os.h"

static int s_token;
static atomic_uint s_said, s_sent;
static char s_profile[512];
static xiaotai_signal_t s_handled;

static void say(const char *text, void *ctx)
{
    assert(text && ctx == &s_token);
    atomic_fetch_add(&s_said, 1U);
}

static xiaotai_err_t publish(const char *json, size_t length, void *ctx)
{
    assert(ctx == &s_token && length < sizeof s_profile);
    memcpy(s_profile, json, length);
    s_profile[length] = '\0';
    atomic_fetch_add(&s_sent, 1U);
    return XIAOTAI_OK;
}

/* The front end of a refused start: nothing may ever reach it. */
static void say_never(const char *text, void *ctx)
{
    (void)text, (void)ctx;
    assert(!"a refused start changed the running desk");
}

static xiaotai_err_t publish_never(const char *json, size_t length, void *ctx)
{
    (void)length;
    say_never(json, ctx);
    return XIAOTAI_FAIL;
}

static void handled(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&s_handled);
}

static void settle(void)
{
    assert(xiaotai_run(handled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_handled, 2000));
}

int main(void)
{
    const xiaotai_app_info_t info = {
        .heading = "test", .product = "companion", .tier = "T1", .interaction = "touch-full", .board = "desk-test",
        .board_title = "Desk test", .board_revision = "v3", .chip = "host", .version = "3.0.0-rc.2", .build = 2,
    };
    const xiaotai_desk_front_t front = {.say = say, .publish = publish, .ctx = &s_token};
    assert(xiaotai_signal_init(&s_handled) == XIAOTAI_OK);

    /* A refused start starts nothing and leaves the chat entry as it was. */
    xiaotai_desk_chat_entry_t chat = {.name = "kept"};
    const xiaotai_desk_front_t mute = {.publish = publish}, deaf = {.say = say};
    assert(xiaotai_desk_assembly_start(NULL, &front, &chat) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_desk_assembly_start(&info, NULL, &chat) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_desk_assembly_start(&info, &front, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_desk_assembly_start(&info, &mute, &chat) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_desk_assembly_start(&info, &deaf, &chat) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_app_info_t bad = info;
    bad.version = "next";
    assert(xiaotai_desk_assembly_start(&bad, &front, &chat) == XIAOTAI_ERR_INVALID_ARG);
    bad = info;
    bad.board = "";
    assert(xiaotai_desk_assembly_start(&bad, &front, &chat) == XIAOTAI_ERR_INVALID_ARG);
    bad = info;
    bad.board_title = NULL;
    assert(xiaotai_desk_assembly_start(&bad, &front, &chat) == XIAOTAI_ERR_INVALID_ARG);
    assert(!strcmp(chat.name, "kept") && !chat.start && !xiaotai_framework_active());

    static const struct {
        uint32_t needs;
        const char *name;
    } k_rounds[] = {
        {XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH, "touch-screen"},
        {XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT | XIAOTAI_NEED_KEY, "voice-keys"},
    };
    for (unsigned round = 1; round <= 2; ++round) {
        xiaotai_app_info_t mine = info;
        xiaotai_desk_front_t given = front;
        mine.needs = k_rounds[round - 1U].needs;
        assert(xiaotai_desk_assembly_start(&mine, &given, &chat) == XIAOTAI_OK && xiaotai_framework_active());
        assert(!strcmp(chat.name, k_rounds[round - 1U].name) && chat.profile && chat.start);
        /* Read during the call only: neither struct is needed afterwards. */
        memset(&mine, 0, sizeof mine);
        memset(&given, 0, sizeof given);
        chat.name = "kept";
        const xiaotai_desk_front_t never = {.say = say_never, .publish = publish_never};
        assert(xiaotai_desk_assembly_start(&info, &never, &chat) == XIAOTAI_ERR_INVALID_STATE);
        assert(!strcmp(chat.name, "kept") && xiaotai_framework_active());

        /* Presence online: the device profile of info goes out through publish. */
        const xiaotai_args_t up = {.value = 1};
        assert(xiaotai_event_emit("presence.changed", &up, NULL, 0) == XIAOTAI_OK);
        settle();
        assert(atomic_load(&s_sent) == round);
        assert(strstr(s_profile, "\"firmware_version\":\"3.0.0\",\"build_number\":2"));
        assert(strstr(s_profile, "desk-test") && strstr(s_profile, "host"));

        /* An intent of the desk reaches say. */
        const unsigned before = atomic_load(&s_said);
        assert(xiaotai_intent_post("desk.ai", NULL) == XIAOTAI_OK);
        settle();
        assert(atomic_load(&s_said) > before);
        xiaotai_framework_reset();
        assert(!xiaotai_framework_active());
    }
    puts("desk assembly: refused, started twice, said and sent");
    return 0;
}
