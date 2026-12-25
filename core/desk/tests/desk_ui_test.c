// SPDX-License-Identifier: MIT
/* What xiaotai/desk_ui_contract.h promises for the arguments a front end may
 * leave out, and which activity holds the audio when several are open. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/ai_chat.h"
#include "xiaotai/call.h"
#include "xiaotai/desk_ui_contract.h"
#include "xiaotai/intercom.h"

static void names(uint8_t call, uint8_t ai, uint8_t intercom, const char *activity)
{
    const xiaotai_desk_status_t status = {.call = call, .ai = ai, .intercom = intercom};
    xiaotai_desk_ui_names_t out = {0};
    xiaotai_desk_ui_names(&status, &out);
    assert(!strcmp(out.activity, activity));
    assert(out.call && out.ai && out.intercom);
}

int main(void)
{
    /* No snapshot reads as an idle desk; no place for the answer is ignored. */
    xiaotai_desk_ui_names_t out = {0};
    xiaotai_desk_ui_names(NULL, &out);
    assert(!strcmp(out.activity, "none") && !strcmp(out.call, "idle"));
    assert(!strcmp(out.ai, "idle") && !strcmp(out.intercom, "idle"));
    xiaotai_desk_ui_names(NULL, NULL);
    xiaotai_desk_ui_names(&(xiaotai_desk_status_t){0}, NULL);

    /* A call comes before the AI chat, the AI chat before the room; paused is not holding. */
    names(XIAOTAI_CALL_TALKING, XIAOTAI_AI_CHAT_SPEAKING, XIAOTAI_INTERCOM_TALKING, "call");
    names(XIAOTAI_CALL_IDLE, XIAOTAI_AI_CHAT_SPEAKING, XIAOTAI_INTERCOM_TALKING, "ai");
    names(XIAOTAI_CALL_IDLE, XIAOTAI_AI_CHAT_PAUSED, XIAOTAI_INTERCOM_RECEIVING, "room");
    names(XIAOTAI_CALL_IDLE, XIAOTAI_AI_CHAT_PAUSED, XIAOTAI_INTERCOM_SUSPENDED, "none");
    /* A code this build does not know still has words. */
    names(UINT8_MAX, UINT8_MAX, UINT8_MAX, "call");

    /* The sample book, with and without a place for the counts. */
    xiaotai_desk_ui_contacts_t counts = {0};
    assert(xiaotai_desk_ui_sample_contacts(NULL) == XIAOTAI_OK);
    assert(xiaotai_desk_ui_sample_contacts(&counts) == XIAOTAI_OK);
    assert(counts.total == 4 && counts.device == 2 && counts.wechat == 2);
    puts("desk_ui: ok");
    return 0;
}
