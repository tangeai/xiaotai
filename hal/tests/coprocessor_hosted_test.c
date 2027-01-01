// SPDX-License-Identifier: MIT
#include "coprocessor_host.h"
#include "xiaotai/drivers/coprocessor_hosted.h"
#include "xiaotai/hal.h"
#include <assert.h>
#include <string.h>

static xiaotai_network_stage_t last;
static void progress(xiaotai_network_stage_t stage, uint8_t percent, void *ctx)
{
    (void)ctx;
    last = stage;
    assert(percent == (stage == XIAOTAI_NETWORK_READY ? 100 : 0));
}

int main(void)
{
    const xiaotai_network_t *net = NULL;
    const xiaotai_coprocessor_hosted_config_t config = {.link_timeout_ms = 5};
    assert(xiaotai_coprocessor_hosted_create(NULL, &net) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_coprocessor_hosted_create(&config, &net) == XIAOTAI_ERR_NOT_SUPPORTED && !net);
    host_coprocessor_t sample = {.chip_id = 0x12345678, .ready_after_ms = 8, .project = "radio",
                                 .version = "v1", .platform = "sdk", .protocol = "3.0.7",
                                 .elf_sha256 = {0xab, 0x01}};
    host_coprocessor_install(&sample);
    assert(xiaotai_coprocessor_hosted_create(&config, &net) == XIAOTAI_OK);
    xiaotai_coprocessor_info_t info;
    assert(net->coprocessor_info(net->self, true, &info) == XIAOTAI_ERR_NOT_FOUND);
    assert(net->prepare(net->self, false, progress, NULL) == XIAOTAI_ERR_TIMEOUT);
    assert(last == XIAOTAI_NETWORK_NO_LINK);
    assert(net->prepare(net->self, true, progress, NULL) == XIAOTAI_OK);
    assert(last == XIAOTAI_NETWORK_READY);
    strcpy(sample.version, "v2");
    assert(net->coprocessor_info(net->self, false, &info) == XIAOTAI_OK);
    assert(!strcmp(info.version, "v1") && !strcmp(info.project, "radio"));
    assert(!strcmp(info.platform, "sdk") && !strcmp(info.protocol, "3.0.7"));
    assert(strlen(info.elf_sha256) == 64 && !strncmp(info.elf_sha256, "ab01", 4));
    assert(net->coprocessor_info(net->self, true, &info) == XIAOTAI_OK && !strcmp(info.version, "v2"));
    sample.read_error = XIAOTAI_ERR_INVALID_STATE;
    assert(net->coprocessor_info(net->self, true, &info) == XIAOTAI_ERR_NOT_FOUND);
    sample.read_error = XIAOTAI_OK;
    memset(sample.elf_sha256, 0, sizeof(sample.elf_sha256));
    assert(net->prepare(net->self, false, progress, NULL) == XIAOTAI_OK);
    assert(last == XIAOTAI_NETWORK_READY);
    assert(net->coprocessor_info(net->self, false, &info) == XIAOTAI_OK);
    assert(strspn(info.elf_sha256, "0") == 64 && info.elf_sha256[64] == '\0');
    assert(net->coprocessor_info(net->self, true, &info) == XIAOTAI_OK);
    assert(strspn(info.elf_sha256, "0") == 64 && info.elf_sha256[64] == '\0');
    sample.project[0] = 0;
    assert(net->prepare(net->self, true, progress, NULL) == XIAOTAI_ERR_NOT_FOUND);
    assert(last == XIAOTAI_NETWORK_UNSUPPORTED);
    return 0;
}
