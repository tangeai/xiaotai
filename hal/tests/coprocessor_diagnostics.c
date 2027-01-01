// SPDX-License-Identifier: MIT
/* Compiled with and without the board's expected protocol by test_p4_link_diagnostics.py. */
#include "xiaotai/port/log.h"
#include "xiaotai/port/coprocessor.h"
#include "xiaotai/drivers/coprocessor_hosted.h"
#include "xiaotai/hal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned warnings;
static char report[512];
static xiaotai_err_t result;
static uint8_t digest_byte = 0xab;

bool xiaotai_log_enabled(uint8_t level, const char *tag)
{
    assert(level == XIAOTAI_LOG_LEVEL_WARN && !strcmp(tag, "xiaotai_hosted"));
    ++warnings;
    return true;
}

int64_t xiaotai_time_us(void) { return 1000; }

static xiaotai_err_t wait_ready(uint32_t ms, uint32_t *chip)
{
    assert(ms == 100);
    *chip = 0x1234000d;
    return XIAOTAI_OK;
}

static xiaotai_err_t identify(xiaotai_coprocessor_identity_t *out)
{
    if (result) return result;
    assert(out->capacity >= sizeof("eh_cp_wifi_sta"));
    strcpy(out->project, "eh_cp_wifi_sta");
    strcpy(out->version, "v1.4");
    strcpy(out->platform, "sdk6");
    strcpy(out->protocol, "2.13.1");
    memset(out->elf_sha256, digest_byte, sizeof(out->elf_sha256));
    return XIAOTAI_OK;
}

static xiaotai_chip_cap_t discovery = {sizeof(discovery), XIAOTAI_CHIP_DISCOVERY, 1, 7, 0, 0, 0, 0, NULL};
static const xiaotai_coprocessor_ops_t ops = {wait_ready, identify};
static xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_COPROCESSOR, 1, 0, 0,
                                 XIAOTAI_COPROCESSOR_IDENTITY, 32, sizeof(ops), &ops};

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    if (id == XIAOTAI_CHIP_DISCOVERY) return &discovery;
    assert(discovery.minor >= 8 && id == XIAOTAI_CHIP_COPROCESSOR);
    return &cap;
}

static void capture(void *ctx, const char *line)
{
    (void)ctx;
    snprintf(report, sizeof(report), "%s", line);
}

int main(void)
{
    const xiaotai_coprocessor_hosted_config_t cfg = {.link_timeout_ms = 100};
    const xiaotai_network_t *net = NULL;
    assert(xiaotai_coprocessor_hosted_create(&cfg, &net) == XIAOTAI_ERR_NOT_SUPPORTED);
    discovery.minor = 8;
    cap.ops_size--;
    assert(xiaotai_coprocessor_hosted_create(&cfg, &net) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops_size++;
    cap.features = 0;
    assert(xiaotai_coprocessor_hosted_create(&cfg, &net) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = XIAOTAI_COPROCESSOR_IDENTITY;
    assert(xiaotai_coprocessor_hosted_create(&cfg, &net) == XIAOTAI_OK);
    result = XIAOTAI_ERR_TIMEOUT;
    assert(net->prepare(net->self, false, NULL, NULL) == result);
    result = XIAOTAI_FAIL;
    assert(net->prepare(net->self, false, NULL, NULL) == result);
    result = XIAOTAI_ERR_NOT_FOUND;
    assert(net->prepare(net->self, false, NULL, NULL) == result);
    assert(warnings == 3);
    xiaotai_coprocessor_hosted_report(net, capture, NULL);
    puts(report);
    result = XIAOTAI_OK;
    assert(net->prepare(net->self, true, NULL, NULL) == XIAOTAI_OK);
    xiaotai_coprocessor_hosted_report(net, capture, NULL);
    puts(report);
    digest_byte = 0;
    assert(net->prepare(net->self, false, NULL, NULL) == XIAOTAI_OK);
    xiaotai_coprocessor_hosted_report(net, capture, NULL);
    assert(warnings == 3);
    assert(strstr(report, "eh_cp_wifi_sta v1.4 (sdk sdk6, protocol 2.13.1, elf 0000000000000000)"));
    return 0;
}
