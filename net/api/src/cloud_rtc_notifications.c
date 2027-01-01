// SPDX-License-Identifier: MIT
#include "cloud_rtc_owner.h"
#include "cloud_hw_ctrl_internal.h"
#if XIAOTAI_FEATURE_AI_TALK
#include "cloud_turn.h"
#endif

/* An item is owned by exactly one of the early FIFO, the framework job or
 * the default reply FIFO. No session pointer crosses the framework queue. */
static bool hw_push(HwQueue *q, HwDelivery *item)
{
    if (q->count >= XIAOTAI_FRAMEWORK_QUEUE_DEPTH) return false;
    item->next = NULL;
    if (q->tail) q->tail->next = item;
    else q->head = item;
    q->tail = item;
    ++q->count;
    return true;
}

static HwDelivery *hw_pop(HwQueue *q)
{
    HwDelivery *item = q->head;
    if (item) {
        q->head = item->next;
        if (!q->head) q->tail = NULL;
        --q->count;
    }
    return item;
}

/* Quotes keep escaped client control characters on a single log line. */
static void hw_quote(char *buf, size_t cap, const char *text)
{
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, buf, cap);
    xiaotai_json_put_string(&w, NULL, text);
}

static void hw_log(const xiaotai_hw_ctrl_cmd_t *cmd)
{
    if (!xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "hw_ctrl")) return;
    char field[6 * XIAOTAI_HW_CTRL_FIELD_CHARS_MAX + 3];
    char value[6 * (XIAOTAI_HW_CTRL_VALUE_CAP - 1) + 3];
    char id[6 * (XIAOTAI_HW_CTRL_REQ_ID_CAP - 1) + 3];
    hw_quote(field, sizeof field, cmd->field);
    hw_quote(value, sizeof value, cmd->value);
    hw_quote(id, sizeof id, cmd->req_id);
    XIAOTAI_LOGD("hw_ctrl", "gen=%llu control=%s field=%s action=%s value=%s seq=%llu req_id=%s ts=%llu",
                 (unsigned long long)cmd->generation, cmd->control, field, cloud_hw_action_name(cmd->action),
                 value, (unsigned long long)cmd->seq, id, (unsigned long long)cmd->ts_ms);
}

static void hw_dispatch(void *ctx)
{
    HwDelivery *item = ctx;
    const xiaotai_hw_ctrl_cmd_t *cmd = &item->cmd;
    if (item->error) {
        XIAOTAI_LOGW("hw_ctrl", "gen=%llu err=%d", (unsigned long long)cmd->generation, (int)item->error);
        xiaotai_mem_free(item);
        return;
    }
    hw_log(cmd);
    /* The FIFO places this callback before ENDED, even if the transport
     * has already closed. Only outbound admission depends on link state. */
    Run *r = item->run;
    if (r->generation == cmd->generation) {
        Session *s = r->session;
        s->hw_dispatching = true;
        bool handled = s->hw_handler && s->hw_handler(s->hw_ctx, cmd);
        s->hw_dispatching = false;
        if (!handled && run_phase_get(r) == CONNECTED && !stopping(r)) {
            xiaotai_critical_enter(&r->lock);
            bool queued = hw_push(&r->hw_acks, item);
            xiaotai_critical_exit(&r->lock);
            if (queued) {
                item = NULL;
                wake(r);
            } else {
                XIAOTAI_LOGW("hw_ctrl", "gen=%llu ack queue full", (unsigned long long)r->generation);
            }
        }
    }
    cloud_rtc_unpin_live();
    xiaotai_mem_free(item);
}

static void hw_post(Run *r, HwDelivery *item)
{
    /* Queue the public event before the handler, in the same FIFO as
     * CONNECTED and ENDED. An ordinary subscriber never claims the reply. */
    if (!item->error) {
        item->error = xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_HW_CTRL, NULL,
                                         &item->cmd, sizeof item->cmd);
        if (item->error) r->delivery_failed = true;
    }
    /* Pin here, before this RTC owner can unpublish the generation. */
    if (!item->error) {
        item->run = cloud_rtc_pin_live();
        if (!item->run) {
            r->delivery_failed = true;
            xiaotai_mem_free(item);
            return;
        }
    }
    if (xiaotai_run(hw_dispatch, item)) {
        if (!item->error) {
            cloud_rtc_unpin_live();
            r->delivery_failed = true;
        }
        xiaotai_mem_free(item);
    }
}

static void hw_receive(Run *r, xiaotai_rtc_conn_t conn, const uint8_t *data, size_t size)
{
    if (!current(r, conn)) return;
    HwDelivery *item = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof *item);
    if (!item) {
        r->delivery_failed = true;
        return;
    }
    item->error = xiaotai_cloud_hw_ctrl_decode((const char *)data, size, r->generation, &item->cmd);
    if (item->error) item->cmd.generation = r->generation;
    if (item->error || run_phase_get(r) == CONNECTED) hw_post(r, item);
    else if (!hw_push(&r->data->hw_early, item)) {
        xiaotai_mem_free(item);
        r->delivery_failed = true;
    }
}

void cloud_rtc_hw_send_defaults(Run *r, xiaotai_rtc_backend_t b)
{
    /* Detach a finite batch. The backend may deliver new commands inline. */
    xiaotai_critical_enter(&r->lock);
    HwQueue batch = r->hw_acks;
    r->hw_acks = (HwQueue){.head = NULL};
    xiaotai_critical_exit(&r->lock);
    HwDelivery *item;
    while ((item = hw_pop(&batch))) {
        char buf[512]; /* fixed envelope, slot and up to 64 six-byte escapes */
        size_t len;
        int detail = 0;
        xiaotai_err_t e = cloud_hw_default_ack(&item->cmd, buf, sizeof buf, &len);
        if (!e && r->generation == item->cmd.generation && current(r, r->conn))
            e = b.ops->command ? b.ops->command(b.self, r->conn, XIAOTAI_HW_CTRL_ACK_ID,
                                                (const uint8_t *)buf, len, &detail) : XIAOTAI_ERR_NOT_SUPPORTED;
        if (e) XIAOTAI_LOGW("hw_ctrl", "gen=%llu ack err=%d", (unsigned long long)r->generation, (int)e);
        xiaotai_mem_free(item);
    }
}

static xiaotai_err_t emit_command(Run *r, uint32_t word, const uint8_t *data, uint16_t size)
{
    Command command = {.generation = r->generation, .word = word, .size = size};
    if (size) memcpy(command.data, data, size);
    return xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND, NULL, &command, sizeof command);
}

static void post(Run *r, bool key, uint8_t stream, uint32_t word, const uint8_t *data, uint16_t size)
{
    xiaotai_err_t e;
    if (key) {
        const Key request = {r->generation, stream};
        e = xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, NULL, &request, sizeof request);
    } else {
#if XIAOTAI_FEATURE_ROOM || CLOUD_CONTACTS
        cloud_rtc_dispatch_signal(r, word, data, size);
#endif
        e = emit_command(r, word, data, size);
    }
    if (e) r->delivery_failed = true;
}

static void release_early(Notification *n)
{
    if (n->data) {
        erase(n->data, n->size);
        xiaotai_mem_free(n->data);
    }
    *n = (Notification){.data = NULL};
}

/* Only the owner holds these copies, between an inline upcall and CONNECTED.
 * A final batch may already be closed when its prefix must be delivered. */
void cloud_rtc_flush_early(Run *r, bool final)
{
    for (unsigned i = 0; i < r->count; ++i) {
        Notification *n = &r->data->early[i];
        if (!r->delivery_failed && (final || !stopping(r)))
            post(r, n->key, n->stream, n->word, n->data, n->size);
        release_early(n);
    }
    r->count = 0;
    HwDelivery *item;
    while ((item = hw_pop(&r->data->hw_early))) {
        if (!r->delivery_failed && (final || !stopping(r))) hw_post(r, item);
        else xiaotai_mem_free(item);
    }
}

void cloud_rtc_notify(Run *r, xiaotai_rtc_conn_t conn, bool key, uint8_t stream, uint32_t word,
                   const uint8_t *data, size_t size)
{
    if (!current(r, conn))
        return;
    if ((size && !data) || size > XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX ||
        r->count == sizeof r->data->early / sizeof *r->data->early) {
        r->delivery_failed = true;
        return;
    }
    if (run_phase_get(r) == CONNECTED) {
        post(r, key, stream, word, data, (uint16_t)size);
        return;
    }
    uint8_t *copy = NULL;
    if (size) {
        copy = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, size);
        if (!copy) {
            r->delivery_failed = true;
            return;
        }
        memcpy(copy, data, size);
    }
    r->data->early[r->count++] = (Notification){copy, word, (uint16_t)size, stream, key};
}

void cloud_rtc_on_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
#if XIAOTAI_FEATURE_WECHAT
    Run *run = ctx;
    if (word == HANGUP_WORD && conn && conn == run->conn && run->invitation)
        run->voip_state = PEER_LEFT;
#endif
    if (word == XIAOTAI_HW_CTRL_CMD_ID) {
        hw_receive(ctx, conn, data, size);
        return;
    }
#if XIAOTAI_FEATURE_AI_TALK
    Run *r = ctx;
    /* A backend may deliver end_session inside send(), before the
     * business worker can run or even observe CONNECTED. */
    const int phase = run_phase_get(r);
    if ((phase == DIALING || phase == CONNECTED) && current(r, conn) &&
        size <= XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX) {
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        bool fence;
        if (r->turn && !turn_note(r->turn, word, data, size, &fence)) {
            if (r->turn->closed) retire_uplink(r);
            return;
        }
        if (r->turn && fence) {
            r->begin_pending = true;
            r->begin_queued = false;
            r->begin_deadline = after_ms(3000);
        }
#else
        if (r->mode == RTC(DIAL) && !r->device && !r->invitation && !r->data->room[0] &&
            turn_method(word, data, size) == TURN_END)
            retire_uplink(r);
#endif
    }
#endif
    cloud_rtc_notify(ctx, conn, false, 0, word, data, size);
}
#if CLOUD_VIDEO
void cloud_rtc_on_key(void *ctx, xiaotai_rtc_conn_t conn, uint8_t stream)
{
    cloud_rtc_notify(ctx, conn, true, stream, 0, NULL, 0);
}
#endif

void cloud_rtc_clear_notifications(Run *r)
{
    for (unsigned i = 0; i < r->count; ++i) release_early(&r->data->early[i]);
    HwDelivery *item;
    while ((item = hw_pop(&r->data->hw_early))) xiaotai_mem_free(item);
    while ((item = hw_pop(&r->hw_acks))) xiaotai_mem_free(item);
}
