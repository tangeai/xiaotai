// SPDX-License-Identifier: MIT
/* The desk's part of xiaotai/desk_ui_contract.h that no other source of ②
 * already defines: the words for a snapshot's state codes and the sample
 * contacts book. */
#include "xiaotai/desk_ui_contract.h"

#include "xiaotai/ai_chat.h"
#include "xiaotai/call.h"
#include "xiaotai/contacts.h"
#include "xiaotai/desk.h"
#include "xiaotai/intercom.h"

/* The contract promises its readers that 0 is idle. */
_Static_assert(XIAOTAI_CALL_IDLE == 0 && XIAOTAI_AI_CHAT_IDLE == 0 && XIAOTAI_INTERCOM_IDLE == 0, "idle is 0");

static const char *activity(const xiaotai_desk_status_t *status)
{
    if (status->call != XIAOTAI_CALL_IDLE) return "call";
    if (status->ai == XIAOTAI_AI_CHAT_LISTENING || status->ai == XIAOTAI_AI_CHAT_THINKING ||
        status->ai == XIAOTAI_AI_CHAT_SPEAKING)
        return "ai";
    if (status->intercom == XIAOTAI_INTERCOM_LISTENING || status->intercom == XIAOTAI_INTERCOM_TALKING ||
        status->intercom == XIAOTAI_INTERCOM_RECEIVING)
        return "room";
    return "none";
}

void xiaotai_desk_ui_names(const xiaotai_desk_status_t *status, xiaotai_desk_ui_names_t *out)
{
    static const xiaotai_desk_status_t idle;
    if (!out) return;
    if (!status) status = &idle;
    out->activity = activity(status);
    out->call = xiaotai_call_state_name((xiaotai_call_state_t)status->call);
    out->ai = xiaotai_ai_chat_state_name((xiaotai_ai_chat_state_t)status->ai);
    out->intercom = xiaotai_intercom_state_name((xiaotai_intercom_state_t)status->intercom);
}

xiaotai_err_t xiaotai_desk_ui_sample_contacts(xiaotai_desk_ui_contacts_t *out)
{
    static const char list[] =
        "{\"code\":200,\"data\":{\"contacts\":["
        "{\"type\":\"device\",\"device_id\":\"dev-kitchen\",\"remark\":\"Kitchen\",\"online\":true,"
        "\"number\":\"8001\"},"
        "{\"type\":\"voip\",\"device_id\":\"wx-alice\",\"name\":\"Alice\"},"
        "{\"type\":\"device\",\"device_id\":\"dev-study\",\"device_name\":\"Study\",\"online\":false},"
        "{\"type\":\"voip\",\"device_id\":\"wx-bob\",\"name\":\"Bob\"}]}}";
    static xiaotai_contact_t storage[4];
    static xiaotai_contacts_t book;
    static xiaotai_json_token_t tokens[48];
    xiaotai_err_t err = xiaotai_contacts_init(&book, storage, sizeof storage / sizeof storage[0]);
    if (err == XIAOTAI_OK) err = xiaotai_contacts_load(&book, list, sizeof list - 1U, tokens, 48);
    if (err == XIAOTAI_OK) err = xiaotai_desk_contacts(&book);
    if (err != XIAOTAI_OK) return err;
    if (out) {
        out->device = (uint16_t)xiaotai_contacts_count(&book, XIAOTAI_CONTACT_DEVICE);
        out->wechat = (uint16_t)xiaotai_contacts_count(&book, XIAOTAI_CONTACT_WECHAT);
        out->total = (uint16_t)xiaotai_contacts_count(&book, XIAOTAI_CONTACT_ANY);
    }
    return XIAOTAI_OK;
}
