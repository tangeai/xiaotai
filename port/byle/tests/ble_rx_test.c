// SPDX-License-Identifier: MIT
#include "ble_rx_internal.h"
#include "byle_startup.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "check failed at line %d\n", __LINE__); abort(); } } while (0)

/* Build 31 A040 example: one byte SSID, zero password bytes. */
static const uint8_t small[] = {0xaa, 0x55, 5, 0x30, 1, 1, 0x41, 0, 0x88};

static void checksum(uint8_t *bytes, size_t size)
{
    unsigned sum = 0;
    for (size_t i = 2; i + 1 < size; ++i) sum += bytes[i];
    bytes[size - 1] = (uint8_t)(0U - sum);
}

static void unchanged(byle_ble_rx_t *rx, xiaotai_err_t expected)
{
    xiaotai_ble_request_t out;
    memset(&out, 0xa5, sizeof out);
    out.struct_size = sizeof out;
    const xiaotai_ble_request_t before = out;
    CHECK(byle_ble_rx_take(rx, &out) == expected);
    CHECK(!memcmp(&out, &before, sizeof out));
}

static void empty(const byle_ble_rx_t *rx)
{
    CHECK(!rx->ready && !rx->used);
    for (size_t i = 0; i < sizeof rx->bytes; ++i) CHECK(!rx->bytes[i]);
}

static void fragments(void)
{
    byle_ble_rx_t rx = {.peer = 9};
    uint8_t full[104] = {0x55, 0xaa, 100, 0x0e, 1, 32};
    memset(full + 6, 0x91, 32);
    full[38] = 64;
    memset(full + 39, 0x83, 64);
    checksum(full, sizeof full);
    for (size_t cut = 1; cut < sizeof full; ++cut) {
        uint8_t part[sizeof full];
        memcpy(part, full, cut);
        CHECK(!byle_ble_rx_feed(&rx, 9, part, cut, UINT32_MAX - 99));
        memset(part, 0, sizeof part); /* ATT can reuse the buffer immediately. */
        unchanged(&rx, XIAOTAI_ERR_TIMEOUT);
        CHECK(!byle_ble_rx_feed(&rx, 9, full + cut, sizeof full - cut, 1899));
        CHECK(byle_ble_rx_feed(&rx, 9, full, sizeof full, 1900) == XIAOTAI_ERR_BUSY);
        xiaotai_ble_request_t out = {.struct_size = sizeof out};
        CHECK(!byle_ble_rx_take(&rx, &out));
        CHECK(out.request_id && out.ssid_bytes == 32 && out.password_bytes == 64);
        CHECK(!memcmp(out.ssid, full + 6, 32) && !memcmp(out.password, full + 39, 64));
        empty(&rx);
        unchanged(&rx, XIAOTAI_ERR_BUSY);
        CHECK(byle_ble_rx_feed(&rx, 9, full, sizeof full, 1901) == XIAOTAI_ERR_BUSY);
        CHECK(!byle_ble_rx_complete(&rx, 9, out.request_id));
        unchanged(&rx, XIAOTAI_ERR_TIMEOUT);
    }
}

static void lifetime(void)
{
    byle_ble_rx_t rx = {.sequence = UINT32_MAX};
    CHECK(byle_ble_rx_feed(&rx, 0, small, sizeof small, 0) == XIAOTAI_ERR_NOT_FOUND);
    byle_ble_rx_bind(&rx, 7);
    CHECK(!byle_ble_rx_feed(&rx, 7, small, 6, UINT32_MAX - 99));
    byle_ble_rx_expire(&rx, 1899);
    CHECK(rx.used == 6);
    byle_ble_rx_expire(&rx, 1900);
    empty(&rx);
    CHECK(!byle_ble_rx_feed(&rx, 7, small, 4, 0));
    CHECK(byle_ble_rx_feed(&rx, 7, small + 4, sizeof small - 4, 2000) != XIAOTAI_OK);
    empty(&rx);
    CHECK(!byle_ble_rx_feed(&rx, 7, small, 2, 2001));
    CHECK(!byle_ble_rx_feed(&rx, 7, small, sizeof small, 4001));
    byle_ble_rx_expire(&rx, 8000);
    xiaotai_ble_request_t out = {.struct_size = sizeof out - 1};
    CHECK(byle_ble_rx_take(&rx, &out) == XIAOTAI_ERR_INVALID_SIZE && !out.request_id);
    out.struct_size = sizeof out;
    CHECK(!byle_ble_rx_take(&rx, &out) && out.request_id == 1);
    CHECK(out.ssid_bytes == 1 && out.ssid[0] == 0x41 && !out.password_bytes);
    CHECK(!byle_ble_rx_route(&rx, 0) && byle_ble_rx_route(&rx, 1) == 7);
    byle_ble_rx_bind(&rx, 7); /* A repeated notification must not clear a live reply. */
    CHECK(byle_ble_rx_complete(&rx, 8, 1) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(byle_ble_rx_route(&rx, 1) == 7);
    byle_ble_rx_bind(&rx, 0);
    CHECK(out.ssid[0] == 0x41 && !byle_ble_rx_route(&rx, 1));
    byle_ble_rx_bind(&rx, 8);
    for (size_t i = 0; i < sizeof small; ++i) {
        CHECK(byle_ble_rx_feed(&rx, 7, small, 1, 0) == XIAOTAI_ERR_NOT_FOUND);
        CHECK(!byle_ble_rx_feed(&rx, 8, small + i, 1, (uint32_t)i * 1500));
    }
    CHECK(!byle_ble_rx_take(&rx, &out) && out.request_id == 2);
    CHECK(byle_ble_rx_complete(&rx, 8, 1) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(byle_ble_rx_route(&rx, 2) == 8);
    CHECK(!byle_ble_rx_complete(&rx, 8, 2));
    CHECK(byle_ble_rx_complete(&rx, 8, 2) == XIAOTAI_ERR_NOT_FOUND);
    for (size_t n = 1; n <= sizeof small; ++n) {
        CHECK(!byle_ble_rx_feed(&rx, 8, small, n, 0));
        byle_ble_rx_bind(&rx, 0);
        empty(&rx);
        byle_ble_rx_bind(&rx, 8);
        unchanged(&rx, XIAOTAI_ERR_TIMEOUT);
    }
}

static void malformed(void)
{
    byle_ble_rx_t rx = {.peer = 1};
    const uint8_t sample[] = {0xaa, 0x55, 6, 0x30, 1, 1, 0x41, 1, 0x42, 0};
    const uint8_t changes[][2] = {
        {0, 0}, {1, 0}, {2, 0}, {2, 5}, {2, 101}, {2, 255}, {3, 0}, {4, 6},
        {5, 0}, {5, 33}, {5, 32}, {6, 0}, {7, 0}, {7, 65}, {8, 0},
    };
    uint8_t bytes[sizeof sample];
    for (size_t i = 0; i < sizeof changes / sizeof *changes; ++i) {
        memcpy(bytes, sample, sizeof bytes);
        bytes[changes[i][0]] = changes[i][1];
        checksum(bytes, sizeof bytes);
        CHECK(byle_ble_rx_feed(&rx, 1, bytes, sizeof bytes, 0) != XIAOTAI_OK);
        empty(&rx);
        unchanged(&rx, XIAOTAI_ERR_TIMEOUT);
    }
    CHECK(byle_ble_rx_feed(&rx, 1, sample, sizeof sample, 0) == XIAOTAI_ERR_INVALID_CRC);
    CHECK(!byle_ble_rx_feed(&rx, 1, small, 1, 0));
    CHECK(byle_ble_rx_feed(&rx, 1, small, SIZE_MAX, 0) == XIAOTAI_ERR_INVALID_SIZE);
    empty(&rx);
    CHECK(!byle_ble_rx_feed(&rx, 1, small, 2, 0));
    CHECK(byle_ble_rx_feed(&rx, 1, NULL, 1, 0) == XIAOTAI_ERR_INVALID_ARG);
    empty(&rx);
    CHECK(!byle_ble_rx_feed(&rx, 1, small, 2, 0));
    CHECK(byle_ble_rx_feed(&rx, 1, small, 0, 0) == XIAOTAI_ERR_INVALID_SIZE);
    empty(&rx);
    CHECK(!rx.sequence && !rx.pending);
    /* A one-byte password is structurally valid. Only the network layer
     * can accept or reject it by policy. Recover after the rejected frames. */
    memcpy(bytes, sample, sizeof bytes);
    checksum(bytes, sizeof bytes);
    CHECK(!byle_ble_rx_feed(&rx, 1, bytes, sizeof bytes, 0));
    xiaotai_ble_request_t out;
    memset(&out, 0xa5, sizeof out);
    out.struct_size = sizeof out;
    CHECK(!byle_ble_rx_take(&rx, &out) && out.request_id == 1);
    CHECK(out.ssid_bytes == 1 && out.ssid[0] == 0x41 && !out.ssid[1]);
    CHECK(out.password_bytes == 1 && out.password[0] == 0x42 && !out.password[1]);
    empty(&rx);
    byle_ble_rx_bind(&rx, 0);
    CHECK(byle_ble_rx_complete(&rx, 1, 1) == XIAOTAI_ERR_NOT_FOUND);
}

int main(void)
{
    fragments();
    lifetime();
    malformed();
    CHECK(byle_ble_rx_check());
    return 0;
}
