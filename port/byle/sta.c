// SPDX-License-Identifier: MIT
/* Private BK7238 old-UART framing. No radio, policy, storage or registration. */
#include "sta_internal.h"
#include <string.h>

enum { CONFIG = 0xa5, STATUS = 0x54, STATUS_QUERY = 0xa6, LINK = 3 };
enum { SSID_LIMIT = 32, PASSWORD_LIMIT = 64, STATUS_SIZE = 8 };

_Static_assert(sizeof(byle_sta_t) == 112 && _Alignof(byle_sta_t) == 4, "STA owner storage");
_Static_assert(BYLE_STA_MAX_FRAME == 9 + SSID_LIMIT + PASSWORD_LIMIT, "A5 capacity");

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

/* CRC-16/XMODEM over the command and its payload, including both terminators. */
static uint16_t checksum(const uint8_t *p, size_t n)
{
    uint16_t crc = 0;
    for (size_t i = 0; i < n; ++i) {
        crc ^= (uint16_t)(p[i] << 8);
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}

/* Caller has already bounded the complete frame size. */
static xiaotai_err_t envelope(const uint8_t *frame, size_t size)
{
    if (frame[0] != 0xaa || frame[1] != 0x55) return XIAOTAI_ERR_INVALID_RESPONSE;
    if (be16(frame + 2) != size - 6) return XIAOTAI_ERR_INVALID_SIZE;
    if (checksum(frame + 4, size - 6) != be16(frame + size - 2)) return XIAOTAI_ERR_INVALID_CRC;
    return XIAOTAI_OK;
}

xiaotai_err_t byle_sta_check_config(const uint8_t *frame, size_t size)
{
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    if (size < 10 || size > BYLE_STA_MAX_FRAME) return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_err_t err = envelope(frame, size);
    if (err != XIAOTAI_OK) return err;
    if (frame[4] != CONFIG || frame[size - 3]) return XIAOTAI_ERR_INVALID_RESPONSE;

    const uint8_t *ssid = frame + 5;
    const uint8_t *end = frame + size - 3;
    const uint8_t *sep = memchr(ssid, 0, (size_t)(end - ssid));
    if (!sep || sep == ssid || sep - ssid > SSID_LIMIT) return XIAOTAI_ERR_INVALID_RESPONSE;
    size_t count = (size_t)(end - sep - 1);
    if (count > PASSWORD_LIMIT || memchr(sep + 1, 0, count)) return XIAOTAI_ERR_INVALID_RESPONSE;
    return XIAOTAI_OK;
}

xiaotai_err_t byle_sta_submit(byle_sta_t *sta, byle_sta_enqueue_t enqueue, void *ctx,
                              const uint8_t *ssid, size_t ssid_size,
                              const uint8_t *password, size_t password_size)
{
    if (!sta || !ssid || (!password && password_size)) return XIAOTAI_ERR_INVALID_ARG;
    if (!enqueue) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (sta->phase != BYLE_STA_IDLE) return XIAOTAI_ERR_BUSY;
    if (sta->generation == UINT32_MAX) return XIAOTAI_ERR_INVALID_STATE;
    if (!ssid_size || ssid_size > SSID_LIMIT || password_size > PASSWORD_LIMIT)
        return XIAOTAI_ERR_INVALID_SIZE;
    if (memchr(ssid, 0, ssid_size) || (password_size && memchr(password, 0, password_size)))
        return XIAOTAI_ERR_INVALID_ARG;

    const size_t size = 9 + ssid_size + password_size;
    uint8_t *p = sta->scratch;
    p[0] = 0xaa;
    p[1] = 0x55;
    p[2] = 0;
    p[3] = (uint8_t)(size - 6);
    p[4] = CONFIG;
    memcpy(p + 5, ssid, ssid_size);
    p[5 + ssid_size] = 0;
    if (password_size) memcpy(p + 6 + ssid_size, password, password_size);
    p[size - 3] = 0;
    uint16_t crc = checksum(p + 4, size - 6);
    p[size - 2] = (uint8_t)(crc >> 8);
    p[size - 1] = (uint8_t)crc;

    /* Consume an ID even on failure. A late event must never match a retry. */
    ++sta->generation;
    sta->phase = BYLE_STA_SENDING;
    size_t copied = 0;
    xiaotai_err_t err = enqueue(ctx, sta->generation, p, size, &copied);
    volatile uint8_t *wipe = p;
    for (size_t i = 0; i < sizeof sta->scratch; ++i) wipe[i] = 0;
    if (err == XIAOTAI_OK && copied != size) err = XIAOTAI_ERR_INVALID_SIZE;
    sta->phase = err == XIAOTAI_OK ? BYLE_STA_PENDING : BYLE_STA_IDLE;
    return err;
}

static xiaotai_err_t current(const byle_sta_t *sta, uint32_t generation)
{
    if (!sta) return XIAOTAI_ERR_INVALID_ARG;
    if (!generation || generation != sta->generation || sta->phase == BYLE_STA_IDLE)
        return XIAOTAI_ERR_NOT_FOUND;
    if (sta->phase == BYLE_STA_SENDING) return XIAOTAI_ERR_BUSY;
    if (sta->phase != BYLE_STA_PENDING && sta->phase != BYLE_STA_LINK_INDICATED)
        return XIAOTAI_ERR_INVALID_STATE;
    return XIAOTAI_OK;
}

xiaotai_err_t byle_sta_status(byle_sta_t *sta, uint32_t generation,
                              const uint8_t *frame, size_t size)
{
    xiaotai_err_t err = current(sta, generation);
    if (err != XIAOTAI_OK) return err;
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    if (size != STATUS_SIZE) return XIAOTAI_ERR_INVALID_SIZE;
    err = envelope(frame, size);
    if (err != XIAOTAI_OK) return err;
    if (frame[4] != STATUS && frame[4] != STATUS_QUERY) return XIAOTAI_ERR_INVALID_RESPONSE;

    /* The pinned parser accepts both status opcodes. Only 3 indicates a link.
     * A non-link indication while joining does not prove a terminal failure.
     * After link loss a new attempt requires a fresh, source-bound generation. */
    if (frame[5] == LINK) sta->phase = BYLE_STA_LINK_INDICATED;
    else if (sta->phase == BYLE_STA_LINK_INDICATED) sta->phase = BYLE_STA_IDLE;
    return XIAOTAI_OK;
}

xiaotai_err_t byle_sta_reset(byle_sta_t *sta, uint32_t generation)
{
    xiaotai_err_t err = current(sta, generation);
    if (err != XIAOTAI_OK) return err;
    sta->phase = BYLE_STA_IDLE;
    return XIAOTAI_OK;
}
