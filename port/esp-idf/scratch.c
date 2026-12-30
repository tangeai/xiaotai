// SPDX-License-Identifier: MIT
/* xiaotai/port/scratch.h on ESP-IDF: the data partition named
 * XIAOTAI_SCRATCH_PARTITION, where a board's partition table has one. The
 * flash driver refuses to write into the partition the application runs from,
 * so the scratch is a partition of its own. */
#include "xiaotai/port/scratch.h"

#include <stdatomic.h>
#include <stdint.h>

#include "esp_partition.h"
#include "xiaotai/port/os.h"

static const esp_partition_t *find(void)
{
    /* NULL means unknown. Publish a validated partition or a negative
     * result in one operation, without holding a lock across SDK calls. */
    static const esp_partition_t absent = {0};
    static _Atomic(const esp_partition_t *) cached;
    const esp_partition_t *part = atomic_load(&cached);
    if (!part) {
        const esp_partition_t *candidate = esp_partition_find_first(
            ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, XIAOTAI_SCRATCH_PARTITION);
        if (!candidate || candidate->readonly || candidate->size < XIAOTAI_SCRATCH_SECTOR)
            candidate = &absent;
        if (atomic_compare_exchange_strong(&cached, &part, candidate)) part = candidate;
    }
    return part == &absent ? NULL : part;
}

size_t xiaotai_scratch_size(void)
{
    const esp_partition_t *part = find();
    return part ? part->size : 0;
}

static xiaotai_err_t check(const esp_partition_t *part, size_t offset, size_t bytes)
{
    if (!part) return XIAOTAI_ERR_NOT_SUPPORTED;
    return offset <= part->size && bytes <= part->size - offset ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}

xiaotai_err_t xiaotai_scratch_erase(size_t offset, size_t bytes)
{
    const esp_partition_t *part = find();
    xiaotai_err_t error = check(part, offset, bytes);
    if (error == XIAOTAI_OK && (offset % XIAOTAI_SCRATCH_SECTOR || bytes % XIAOTAI_SCRATCH_SECTOR)) error = XIAOTAI_ERR_INVALID_ARG;
    if (error == XIAOTAI_OK) error = xiaotai_require_internal_stack("scratch.erase");
    if (error != XIAOTAI_OK) return error;
    return esp_partition_erase_range(part, offset, bytes) == ESP_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_scratch_write(size_t offset, const void *data, size_t bytes)
{
    const esp_partition_t *part = find();
    xiaotai_err_t error = data ? check(part, offset, bytes) : XIAOTAI_ERR_INVALID_ARG;
    if (error == XIAOTAI_OK) error = xiaotai_require_internal_stack("scratch.write");
    if (error != XIAOTAI_OK) return error;
    return esp_partition_write(part, offset, data, bytes) == ESP_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_scratch_read(size_t offset, void *data, size_t bytes)
{
    const esp_partition_t *part = find();
    xiaotai_err_t error = data ? check(part, offset, bytes) : XIAOTAI_ERR_INVALID_ARG;
    if (error == XIAOTAI_OK) error = xiaotai_require_internal_stack("scratch.read");
    if (error != XIAOTAI_OK) return error;
    return esp_partition_read(part, offset, data, bytes) == ESP_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}
