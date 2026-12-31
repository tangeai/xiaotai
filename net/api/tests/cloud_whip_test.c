// SPDX-License-Identifier: MIT
/* Seed only identity and the invitation normally supplied by MQTT. The
 * public access, RTC owner, adapter and session collection paths are real. */
#include "cloud_internal.h"
#include <stdio.h>
#include <stdlib.h>

#define CS(name) xiaotai_cloud_service_##name
#define CHECK(expr) do { if (!(expr)) { fprintf(stdout, "%d: %s\n", __LINE__, #expr); exit(1); } } while (0)

static Session *session;
static uint64_t generation;

void whip_start(bool incoming)
{
    ++generation;
    const CS(session_options) options = {
        .builtin_url = "http://srv.test/services", .bind_budget_ms = 5000, .cleanup_margin_ms = 1000};
    CHECK(!CS(session_create)(&options, &session));
    strcpy(session->data->device, "fixture");
    strcpy(session->data->device_secret, "secret");
    session->online_ready = true;
    Invitation *v = incoming ? &session->data->signals.incoming : &session->data->signals.outgoing;
    v->id = v->attempt = generation;
    v->data = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *v->data);
    CHECK(v->data);
    strcpy(v->data->access.peer, "peer");
    strcpy(v->data->access.token, "access");
    CHECK(!CS(rtc_start)(session, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, generation));
}

void whip_dial(void)
{
    CS(access) access;
    CS(voip_ref) ref = {{online_generation(session), generation}};
    CHECK(!CS(voip_access)(session, ref, &access));
    CHECK(!CS(rtc_connect)(session, generation, access.ref));
}

void whip_cancel(bool invitation)
{
    if (invitation) CHECK(!CS(voip_cancel)(session, generation));
    else CHECK(CS(rtc_start)(session, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, generation) == XIAOTAI_ERR_BUSY);
}

void whip_peer_left(void)
{
    signal_lock(session);
    session->data->signals.rtc_invitation = 0;
    cloud_clear_invitation(&session->data->signals.outgoing);
    signal_unlock(session);
}

void whip_collect(void)
{
    CHECK(!CS(rtc_start)(session, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, generation));
    CHECK(!session->rtc && !session->data->signals.outgoing.id && !session->data->signals.incoming.id);
    CHECK(!CS(session_destroy)(&session) && !session);
}
