// SPDX-License-Identifier: MIT
/* xiaotai/port/scratch.h on Beken BK7258 (Armino flash partition API). */
#include "xiaotai/port/scratch.h"
#include "bk_internal.h"

#include <driver/flash_partition.h>
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/os.h"

static bool s_probed;
static bk_logic_partition_t s_part;
static bool s_available;

static void probe_partition(void)
{
    if (s_probed) return;
    s_probed = true;
    const bk_logic_partition_t *info = bk_flash_partition_get_info(BK_PARTITION_USR_CONFIG);
    if (info && info->partition_length >= XIAOTAI_SCRATCH_SECTOR) {
        s_part = *info;
        s_available = true;
    }
}

size_t xiaotai_scratch_size(void)
{
    probe_partition();
    return s_available ? (size_t)s_part.partition_length : 0U;
}

static xiaotai_err_t check_bounds(size_t offset, size_t bytes)
{
    if (!s_available) return XIAOTAI_ERR_NOT_SUPPORTED;
    return offset <= s_part.partition_length && bytes <= s_part.partition_length - offset
               ? XIAOTAI_OK
               : XIAOTAI_ERR_INVALID_ARG;
}

xiaotai_err_t xiaotai_scratch_erase(size_t offset, size_t bytes)
{
    probe_partition();
    xiaotai_err_t err = check_bounds(offset, bytes);
    if (err == XIAOTAI_OK &&
        (offset % XIAOTAI_SCRATCH_SECTOR != 0U || bytes % XIAOTAI_SCRATCH_SECTOR != 0U)) {
        err = XIAOTAI_ERR_INVALID_ARG;
    }
    if (err == XIAOTAI_OK) err = xiaotai_require_internal_stack("scratch.erase");
    if (err != XIAOTAI_OK) return err;
    return bk_flash_partition_erase(BK_PARTITION_USR_CONFIG, (uint32_t)offset, (uint32_t)bytes) == BK_OK
               ? XIAOTAI_OK
               : XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_scratch_write(size_t offset, const void *data, size_t bytes)
{
    probe_partition();
    xiaotai_err_t err = data ? check_bounds(offset, bytes) : XIAOTAI_ERR_INVALID_ARG;
    if (err == XIAOTAI_OK) err = xiaotai_require_internal_stack("scratch.write");
    if (err != XIAOTAI_OK) return err;
    return bk_flash_partition_write(BK_PARTITION_USR_CONFIG, (const uint8_t *)data,
                                    (uint32_t)offset, (uint32_t)bytes) == BK_OK
               ? XIAOTAI_OK
               : XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_scratch_read(size_t offset, void *data, size_t bytes)
{
    probe_partition();
    xiaotai_err_t err = data ? check_bounds(offset, bytes) : XIAOTAI_ERR_INVALID_ARG;
    if (err == XIAOTAI_OK) err = xiaotai_require_internal_stack("scratch.read");
    if (err != XIAOTAI_OK) return err;
    return bk_flash_partition_read(BK_PARTITION_USR_CONFIG, (uint8_t *)data,
                                   (uint32_t)offset, (uint32_t)bytes) == BK_OK
               ? XIAOTAI_OK
               : XIAOTAI_FAIL;
}

#ifdef XIAOTAI_BEKEN_HOST_TEST
void scratch_bk_test_reset(void)
{
    s_probed = false;
    s_available = false;
}
#endif
