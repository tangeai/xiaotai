// SPDX-License-Identifier: MIT
/* MQTT packet handling, outbox and QoS 1 inflight tracking. */
#include "mqtt_internal.h"
#include <string.h>

static void free_item_list(mqtt_outbox_item_t **head, mqtt_outbox_item_t **tail)
{
    mqtt_outbox_item_t *it = *head;
    *head = NULL;
    *tail = NULL;
    while (it) {
        mqtt_outbox_item_t *next = it->next;
        xiaotai_mem_free(it);
        it = next;
    }
}

void bk_mqtt_clear_outbox_locked(xiaotai_mqtt_t *c)
{
    free_item_list(&c->outbox_head, &c->outbox_tail);
    free_item_list(&c->inflight_head, &c->inflight_tail);
    c->outbox_bytes = 0U;
}

static void inflight_append_locked(xiaotai_mqtt_t *c, mqtt_outbox_item_t *it)
{
    it->next = NULL;
    if (c->inflight_tail) c->inflight_tail->next = it;
    else c->inflight_head = it;
    c->inflight_tail = it;
}

static void inflight_ack_locked(xiaotai_mqtt_t *c, uint16_t mid)
{
    mqtt_outbox_item_t *prev = NULL;
    mqtt_outbox_item_t *cur = c->inflight_head;
    while (cur) {
        if (cur->msg_id == mid) {
            if (prev) prev->next = cur->next;
            else c->inflight_head = cur->next;
            if (c->inflight_tail == cur) c->inflight_tail = prev;
            if (c->outbox_bytes >= cur->len) c->outbox_bytes -= cur->len;
            else c->outbox_bytes = 0U;
            xiaotai_mem_free(cur);
            return;
        }
        prev = cur;
        cur = cur->next;
    }
}

static bool inflight_remove_ptr_locked(xiaotai_mqtt_t *c, mqtt_outbox_item_t *target)
{
    mqtt_outbox_item_t *prev = NULL;
    mqtt_outbox_item_t *cur = c->inflight_head;
    while (cur) {
        if (cur == target) {
            if (prev) prev->next = cur->next;
            else c->inflight_head = cur->next;
            if (c->inflight_tail == cur) c->inflight_tail = prev;
            if (c->outbox_bytes >= cur->len) c->outbox_bytes -= cur->len;
            else c->outbox_bytes = 0U;
            xiaotai_mem_free(cur);
            return true;
        }
        prev = cur;
        cur = cur->next;
    }
    return false;
}

static bool packet_id_in_use_locked(const xiaotai_mqtt_t *c, uint16_t mid)
{
    for (const mqtt_outbox_item_t *it = c->inflight_head; it; it = it->next) {
        if (it->msg_id == mid) return true;
    }
    for (const mqtt_outbox_item_t *it = c->outbox_head; it; it = it->next) {
        if (it->msg_id == mid) return true;
    }
    return false;
}

static bool alloc_packet_id_locked(xiaotai_mqtt_t *c, uint16_t *out_mid)
{
    uint16_t cand = c->next_msg_id;
    for (uint32_t tries = 0U; tries < 65535U; ++tries) {
        ++cand;
        if (cand == 0U) cand = 1U;
        if (!packet_id_in_use_locked(c, cand)) {
            c->next_msg_id = cand;
            *out_mid = cand;
            return true;
        }
    }
    return false;
}

/* Re-queue all unacknowledged QoS 1 messages with MQTT DUP=1 at the front of
 * the outbox so a reconnected session retransmits them in order. */
void bk_mqtt_requeue_inflight_locked(xiaotai_mqtt_t *c)
{
    if (!c->inflight_head) return;
    for (mqtt_outbox_item_t *it = c->inflight_head; it; it = it->next) {
        if (it->len > 0U) it->data[0] |= 0x08U; /* DUP flag */
    }
    c->inflight_tail->next = c->outbox_head;
    if (!c->outbox_head) c->outbox_tail = c->inflight_tail;
    c->outbox_head = c->inflight_head;
    c->inflight_head = NULL;
    c->inflight_tail = NULL;
}

size_t bk_mqtt_encode_varint(uint8_t out[4], size_t len)
{
    size_t n = 0U;
    do {
        uint8_t b = (uint8_t)(len % 128U);
        len /= 128U;
        if (len > 0U) b |= 0x80U;
        out[n++] = b;
    } while (len > 0U && n < 4U);
    return n;
}

bool bk_mqtt_drain_outbox_once(xiaotai_mqtt_t *c)
{
    for (;;) {
        bk_mqtt_lock(c);
        if (c->stop_requested || !c->stats.connected || !c->outbox_head) {
            bk_mqtt_unlock(c);
            return true;
        }
        mqtt_outbox_item_t *it = c->outbox_head;
        c->outbox_head = it->next;
        if (!c->outbox_head) c->outbox_tail = NULL;
        it->next = NULL;
        bk_mqtt_unlock(c);

        bk_mqtt_io_lock(c);
        const int rc = bk_mqtt_write_raw_locked(c, it->data, it->len, BK_MQTT_IO_TIMEOUT_MS);
        bk_mqtt_io_unlock(c);

        bk_mqtt_lock(c);
        if (rc == 0) {
            ++c->stats.published;
            if (it->qos == 1U) {
                /* Retain unacknowledged QoS 1 item until matching PUBACK arrives. */
                inflight_append_locked(c, it);
                it = NULL;
            } else {
                if (c->outbox_bytes >= it->len) c->outbox_bytes -= it->len;
                else c->outbox_bytes = 0U;
            }
        } else {
            ++c->stats.publish_failures;
            if (it->qos == 1U && !c->stop_requested) {
                /* Keep QoS 1 item for retransmission on reconnect. */
                it->data[0] |= 0x08U;
                it->next = c->outbox_head;
                if (!c->outbox_head) c->outbox_tail = it;
                c->outbox_head = it;
                it = NULL;
            } else {
                if (c->outbox_bytes >= it->len) c->outbox_bytes -= it->len;
                else c->outbox_bytes = 0U;
            }
        }
        bk_mqtt_unlock(c);
        xiaotai_mem_free(it);
        if (rc != 0) return false;
    }
}

static void emit_protocol_error(xiaotai_mqtt_t *c, int32_t mid)
{
    bk_mqtt_lock(c);
    ++c->stats.errors;
    bk_mqtt_unlock(c);
    const xiaotai_mqtt_event_t ev = {
        .kind = XIAOTAI_MQTT_ERROR,
        .message_id = mid,
        .error = XIAOTAI_MQTT_ERROR_PROTOCOL,
    };
    bk_mqtt_dispatch_event(c, &ev);
}

/* Reads and dispatches one inbound MQTT 3.1.1 packet.
 * Returns: MQTT_RX_PINGRESP = valid response, 1 = other packet, 0 = no packet ready yet, -1 = transport/protocol disconnect. */
int bk_mqtt_handle_inbound_packet(xiaotai_mqtt_t *c)
{
    bk_mqtt_io_lock(c);
    if (c->fd < 0) {
        bk_mqtt_io_unlock(c);
        return -1;
    }

    uint8_t b0 = 0U;
    const int r0 = bk_mqtt_read_some_locked(c, &b0, 1U, 0U);
    if (r0 == -2) {
        bk_mqtt_io_unlock(c);
        return 0;
    }
    if (r0 <= 0) {
        bk_mqtt_io_unlock(c);
        return -1;
    }

    /* Decode MQTT Remaining Length (1..4 bytes). */
    size_t rem_len = 0U;
    size_t mult = 1U;
    bool varint_ok = false;
    for (int i = 0; i < 4; ++i) {
        uint8_t enc = 0U;
        if (bk_mqtt_read_exact_locked(c, &enc, 1U, BK_MQTT_IO_TIMEOUT_MS) != 0) {
            bk_mqtt_io_unlock(c);
            return -1;
        }
        rem_len += (size_t)(enc & 0x7FU) * mult;
        if ((enc & 0x80U) == 0U) {
            varint_ok = true;
            break;
        }
        mult *= 128U;
    }
    if (!varint_ok) {
        bk_mqtt_io_unlock(c);
        emit_protocol_error(c, 0);
        return -1;
    }

    const uint8_t pkt_type = (uint8_t)(b0 >> 4);
    const uint8_t pkt_flags = (uint8_t)(b0 & 0x0FU);

    if (pkt_type == 3U) { /* PUBLISH */
        const bool dup = ((pkt_flags >> 3) & 1U) != 0U;
        const uint8_t qos = (uint8_t)((pkt_flags >> 1) & 3U);
        const bool retained = (pkt_flags & 1U) != 0U;
        /* QoS 2 is unsupported (no PUBREC/PUBREL/PUBCOMP): reject explicitly. */
        if (qos >= 2U || rem_len < 2U) {
            bk_mqtt_io_unlock(c);
            emit_protocol_error(c, 0);
            return -1;
        }

        uint8_t tlen_be[2];
        if (bk_mqtt_read_exact_locked(c, tlen_be, 2U, BK_MQTT_IO_TIMEOUT_MS) != 0) {
            bk_mqtt_io_unlock(c);
            return -1;
        }
        const size_t tlen = ((size_t)tlen_be[0] << 8) | tlen_be[1];
        const size_t var_hdr = 2U + tlen + (qos > 0U ? 2U : 0U);
        if (tlen == 0U || tlen > XIAOTAI_MQTT_TOPIC_MAX || var_hdr > rem_len) {
            bk_mqtt_io_unlock(c);
            emit_protocol_error(c, 0);
            return -1;
        }

        char topic[XIAOTAI_MQTT_TOPIC_MAX + 1U];
        if (bk_mqtt_read_exact_locked(c, (uint8_t *)topic, tlen, BK_MQTT_IO_TIMEOUT_MS) != 0) {
            bk_mqtt_io_unlock(c);
            return -1;
        }
        topic[tlen] = '\0';

        int32_t mid = 0;
        if (qos > 0U) {
            uint8_t mid_be[2];
            if (bk_mqtt_read_exact_locked(c, mid_be, 2U, BK_MQTT_IO_TIMEOUT_MS) != 0) {
                bk_mqtt_io_unlock(c);
                return -1;
            }
            mid = (int32_t)(((uint16_t)mid_be[0] << 8) | mid_be[1]);
            if (mid == 0) {
                bk_mqtt_io_unlock(c);
                emit_protocol_error(c, 0);
                return -1;
            }
        }

        const size_t total = rem_len - var_hdr;
        if (total == 0U) {
            bk_mqtt_io_unlock(c);
            bk_mqtt_lock(c);
            ++c->stats.fragments;
            ++c->stats.messages;
            bk_mqtt_unlock(c);

            const xiaotai_mqtt_event_t ev = {
                .kind = XIAOTAI_MQTT_DATA,
                .message_id = mid,
                .topic = topic,
                .topic_size = tlen,
                .data = NULL,
                .size = 0U,
                .offset = 0U,
                .total = 0U,
                .qos = qos,
                .retained = retained,
                .duplicate = dup,
            };
            bk_mqtt_dispatch_event(c, &ev);
        } else {
            size_t offset = 0U;
            while (offset < total) {
                const size_t left = total - offset;
                const size_t chunk = left < c->rx_cap ? left : c->rx_cap;
                if (bk_mqtt_read_exact_locked(c, c->rx_buf, chunk, BK_MQTT_IO_TIMEOUT_MS) != 0) {
                    bk_mqtt_io_unlock(c);
                    return -1;
                }
                bk_mqtt_io_unlock(c);

                bk_mqtt_lock(c);
                ++c->stats.fragments;
                if (offset + chunk == total) ++c->stats.messages;
                bk_mqtt_unlock(c);

                const xiaotai_mqtt_event_t ev = {
                    .kind = XIAOTAI_MQTT_DATA,
                    .message_id = mid,
                    .topic = topic,
                    .topic_size = tlen,
                    .data = c->rx_buf,
                    .size = chunk,
                    .offset = offset,
                    .total = total,
                    .qos = qos,
                    .retained = retained,
                    .duplicate = dup,
                };
                bk_mqtt_dispatch_event(c, &ev);
                offset += chunk;

                if (offset < total) {
                    bk_mqtt_lock(c);
                    const bool stopping = c->stop_requested;
                    bk_mqtt_unlock(c);
                    if (stopping) return -1;
                    bk_mqtt_io_lock(c);
                    if (c->fd < 0) {
                        bk_mqtt_io_unlock(c);
                        return -1;
                    }
                }
            }
        }

        if (qos == 1U) {
            const uint8_t puback[4] = {0x40U, 0x02U, (uint8_t)(mid >> 8), (uint8_t)(mid & 0xFF)};
            bk_mqtt_io_lock(c);
            const int ack_rc = bk_mqtt_write_raw_locked(c, puback, sizeof(puback), BK_MQTT_IO_TIMEOUT_MS);
            bk_mqtt_io_unlock(c);
            if (ack_rc != 0) return -1;
        }
        return 1;
    }

    if (pkt_type == 4U) { /* PUBACK */
        if (pkt_flags != 0U || rem_len != 2U) {
            bk_mqtt_io_unlock(c);
            emit_protocol_error(c, 0);
            return -1;
        }
        uint8_t mid_be[2];
        if (bk_mqtt_read_exact_locked(c, mid_be, 2U, BK_MQTT_IO_TIMEOUT_MS) != 0) {
            bk_mqtt_io_unlock(c);
            return -1;
        }
        const uint16_t mid = (uint16_t)(((uint16_t)mid_be[0] << 8) | mid_be[1]);
        if (mid == 0U) {
            bk_mqtt_io_unlock(c);
            emit_protocol_error(c, 0);
            return -1;
        }
        /* Hold io_lock across inflight unlink (uniform io_lock -> lock order)
         * so a delayed PUBACK cannot race with SEND_NOW registration/write. */
        bk_mqtt_lock(c);
        inflight_ack_locked(c, mid);
        bk_mqtt_unlock(c);
        bk_mqtt_io_unlock(c);
        const xiaotai_mqtt_event_t ev = {
            .kind = XIAOTAI_MQTT_PUBLISHED,
            .message_id = (int32_t)mid,
        };
        bk_mqtt_dispatch_event(c, &ev);
        return 1;
    }

    if (pkt_type == 9U) { /* SUBACK */
        if (pkt_flags != 0U || rem_len < 3U || rem_len > 2U + XIAOTAI_MQTT_SUBSCRIBE_MAX) {
            bk_mqtt_io_unlock(c);
            emit_protocol_error(c, 0);
            return -1;
        }
        uint8_t payload[2U + XIAOTAI_MQTT_SUBSCRIBE_MAX];
        if (bk_mqtt_read_exact_locked(c, payload, rem_len, BK_MQTT_IO_TIMEOUT_MS) != 0) {
            bk_mqtt_io_unlock(c);
            return -1;
        }
        bk_mqtt_io_unlock(c);
        const int32_t mid = (int32_t)(((uint16_t)payload[0] << 8) | payload[1]);
        const size_t ncodes = rem_len - 2U;
        bool valid_codes = (mid != 0);
        for (size_t i = 0U; i < ncodes && valid_codes; ++i) {
            const uint8_t code = payload[2U + i];
            if (code > 2U && code != XIAOTAI_MQTT_REFUSED) valid_codes = false;
        }
        if (!valid_codes) {
            emit_protocol_error(c, mid);
            return -1;
        }
        const xiaotai_mqtt_event_t ev = {
            .kind = XIAOTAI_MQTT_SUBSCRIBED,
            .message_id = mid,
            .granted = payload + 2U,
            .granted_count = ncodes,
        };
        bk_mqtt_dispatch_event(c, &ev);
        return 1;
    }

    if (pkt_type == 13U) { /* PINGRESP */
        bk_mqtt_io_unlock(c);
        if (pkt_flags != 0U || rem_len != 0U) {
            emit_protocol_error(c, 0);
            return -1;
        }
        return MQTT_RX_PINGRESP;
    }

    bk_mqtt_io_unlock(c);
    emit_protocol_error(c, 0);
    return -1;
}

xiaotai_err_t xiaotai_mqtt_subscribe(xiaotai_mqtt_t *client, const xiaotai_mqtt_topic_t *topics,
                                     size_t count, int32_t *message_id)
{
    if (message_id) *message_id = 0;
    if (!client || !mqtt_port_topics_valid(topics, count)) return XIAOTAI_ERR_INVALID_ARG;
    for (size_t i = 0U; i < count; ++i) {
        if (topics[i].qos >= 2U) return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    bk_mqtt_lock(client);
    if (client->stop.phase != MQTT_STARTED || client->stop_requested || !client->stats.connected) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    uint16_t mid = 0U;
    if (!alloc_packet_id_locked(client, &mid)) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_NO_MEM;
    }
    bk_mqtt_unlock(client);

    size_t rem = 2U;
    for (size_t i = 0U; i < count; ++i) rem += 2U + strlen(topics[i].topic) + 1U;
    uint8_t hdr[5];
    hdr[0] = 0x82U;
    const size_t hlen = 1U + bk_mqtt_encode_varint(hdr + 1U, rem);
    uint8_t *pkt = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, hlen + rem);
    if (!pkt) return XIAOTAI_ERR_NO_MEM;

    size_t pos = 0U;
    memcpy(pkt + pos, hdr, hlen);
    pos += hlen;
    pkt[pos++] = (uint8_t)(mid >> 8);
    pkt[pos++] = (uint8_t)(mid & 0xFFU);
    for (size_t i = 0U; i < count; ++i) {
        const size_t tlen = strlen(topics[i].topic);
        pkt[pos++] = (uint8_t)(tlen >> 8);
        pkt[pos++] = (uint8_t)(tlen & 0xFFU);
        memcpy(pkt + pos, topics[i].topic, tlen);
        pos += tlen;
        pkt[pos++] = topics[i].qos;
    }

    bk_mqtt_io_lock(client);
    bk_mqtt_lock(client);
    const bool ready = (client->stop.phase == MQTT_STARTED && !client->stop_requested &&
                        client->stats.connected);
    bk_mqtt_unlock(client);
    int rc = -2;
    if (ready && client->fd >= 0) {
        rc = bk_mqtt_write_raw_locked(client, pkt, pos, BK_MQTT_IO_TIMEOUT_MS);
    }
    bk_mqtt_io_unlock(client);
    xiaotai_mem_free(pkt);

    if (rc == -2) return XIAOTAI_ERR_INVALID_STATE;
    if (rc != 0) return XIAOTAI_FAIL;
    if (message_id) *message_id = (int32_t)mid;
    return XIAOTAI_OK;
}

static size_t build_publish_packet(uint8_t *dst, const char *topic, size_t tlen, const void *data,
                                   size_t size, uint8_t qos, uint16_t mid)
{
    const size_t rem = 2U + tlen + (qos > 0U ? 2U : 0U) + size;
    uint8_t hdr[5];
    hdr[0] = (uint8_t)(0x30U | ((qos & 3U) << 1));
    const size_t hlen = 1U + bk_mqtt_encode_varint(hdr + 1U, rem);
    size_t pos = 0U;
    memcpy(dst + pos, hdr, hlen);
    pos += hlen;
    dst[pos++] = (uint8_t)(tlen >> 8);
    dst[pos++] = (uint8_t)(tlen & 0xFFU);
    memcpy(dst + pos, topic, tlen);
    pos += tlen;
    if (qos > 0U) {
        dst[pos++] = (uint8_t)(mid >> 8);
        dst[pos++] = (uint8_t)(mid & 0xFFU);
    }
    if (size > 0U) {
        memcpy(dst + pos, data, size);
        pos += size;
    }
    return pos;
}

xiaotai_err_t xiaotai_mqtt_publish(xiaotai_mqtt_t *client, const char *topic, const void *data,
                                   size_t size, uint8_t qos, xiaotai_mqtt_send_t send,
                                   int32_t *message_id)
{
    if (message_id) *message_id = 0;
    size_t packet_bytes = 0U;
    if (!client || !mqtt_port_publish_size(topic, data, size, qos, send, &packet_bytes)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (qos >= 2U) return XIAOTAI_ERR_NOT_SUPPORTED;

    const size_t tlen = strlen(topic);
    const size_t rem = 2U + tlen + (qos > 0U ? 2U : 0U) + size;
    uint8_t hdr_probe[4];
    const size_t total_len = 1U + bk_mqtt_encode_varint(hdr_probe, rem) + rem;

    if (send == XIAOTAI_MQTT_SEND_QUEUED) {
        bk_mqtt_lock(client);
        if (client->stop.phase != MQTT_STARTED || client->stop_requested || !client->stats.connected) {
            bk_mqtt_unlock(client);
            return XIAOTAI_ERR_INVALID_STATE;
        }
        if (total_len > client->outbox_limit ||
            client->outbox_bytes > client->outbox_limit - total_len) {
            ++client->stats.outbox_full;
            bk_mqtt_unlock(client);
            return XIAOTAI_ERR_NO_MEM;
        }
        mqtt_outbox_item_t *it =
            (mqtt_outbox_item_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*it) + total_len);
        if (!it) {
            ++client->stats.outbox_full;
            bk_mqtt_unlock(client);
            return XIAOTAI_ERR_NO_MEM;
        }
        uint16_t mid = 0U;
        if (qos > 0U && !alloc_packet_id_locked(client, &mid)) {
            ++client->stats.outbox_full;
            bk_mqtt_unlock(client);
            xiaotai_mem_free(it);
            return XIAOTAI_ERR_NO_MEM;
        }
        it->next = NULL;
        it->msg_id = mid;
        it->qos = qos;
        it->len = build_publish_packet(it->data, topic, tlen, data, size, qos, mid);
        if (client->outbox_tail) client->outbox_tail->next = it;
        else client->outbox_head = it;
        client->outbox_tail = it;
        client->outbox_bytes += it->len;
        if (client->owner_running) xiaotai_task_notify(&client->owner_task);
        bk_mqtt_unlock(client);

        if (message_id && qos > 0U) *message_id = (int32_t)mid;
        return XIAOTAI_OK;
    }

    /* XIAOTAI_MQTT_SEND_NOW: write synchronously under io_lock.
     * For QoS 1, reserve outbox budget and register the inflight slot under
     * io_lock -> lock BEFORE writing to the socket so a fast PUBACK can never
     * beat registration and concurrent writers cannot exhaust outbox after a
     * wire send; roll back the slot if the write fails. */
    mqtt_outbox_item_t *retained =
        (mqtt_outbox_item_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*retained) + total_len);
    if (!retained) {
        bk_mqtt_lock(client);
        ++client->stats.outbox_full;
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_NO_MEM;
    }

    bk_mqtt_io_lock(client);
    bk_mqtt_lock(client);
    if (client->stop.phase != MQTT_STARTED || client->stop_requested ||
        !client->stats.connected || client->fd < 0) {
        bk_mqtt_unlock(client);
        bk_mqtt_io_unlock(client);
        xiaotai_mem_free(retained);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (qos == 1U &&
        (total_len > client->outbox_limit ||
         client->outbox_bytes > client->outbox_limit - total_len)) {
        ++client->stats.outbox_full;
        bk_mqtt_unlock(client);
        bk_mqtt_io_unlock(client);
        xiaotai_mem_free(retained);
        return XIAOTAI_ERR_NO_MEM;
    }

    uint16_t mid = 0U;
    if (qos > 0U && !alloc_packet_id_locked(client, &mid)) {
        ++client->stats.outbox_full;
        bk_mqtt_unlock(client);
        bk_mqtt_io_unlock(client);
        xiaotai_mem_free(retained);
        return XIAOTAI_ERR_NO_MEM;
    }
    retained->next = NULL;
    retained->msg_id = mid;
    retained->qos = qos;
    retained->len = build_publish_packet(retained->data, topic, tlen, data, size, qos, mid);

    if (qos == 1U) {
        client->outbox_bytes += retained->len;
        inflight_append_locked(client, retained);
    }
    bk_mqtt_unlock(client);

    /* io_lock remains held across write: bk_mqtt_handle_inbound_packet cannot remove
     * retained before we release io_lock. */
    const int rc = bk_mqtt_write_raw_locked(client, retained->data, retained->len, BK_MQTT_IO_TIMEOUT_MS);

    bk_mqtt_lock(client);
    if (rc == 0) {
        ++client->stats.published;
        if (qos == 1U) retained = NULL; /* Owned by inflight list until PUBACK/stop. */
    } else {
        ++client->stats.publish_failures;
        if (qos == 1U) {
            /* Roll back exact pre-reserved node by pointer on wire write failure. */
            if (inflight_remove_ptr_locked(client, retained)) retained = NULL;
        }
    }
    bk_mqtt_unlock(client);
    bk_mqtt_io_unlock(client);
    xiaotai_mem_free(retained);

    if (rc != 0) return XIAOTAI_FAIL;
    if (message_id && qos > 0U) *message_id = (int32_t)mid;
    return XIAOTAI_OK;
}
