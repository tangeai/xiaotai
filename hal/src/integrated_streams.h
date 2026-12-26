// SPDX-License-Identifier: MIT
#pragma once
#include "managed_parts.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/stream.h"
#include "xiaotai/port/os.h"

/* ctx is the address of the query function in the generated board. All
 * tables are immutable. Inspect struct_size before reading any other field. */
static inline const xiaotai_chip_cap_t *integrated_cap(void *ctx, uint32_t id,
                                                       uint32_t major, uint32_t minor,
                                                       uint32_t features, size_t ops_size)
{
    xiaotai_chip_query_t query = ctx ? *(const xiaotai_chip_query_t *)ctx : NULL;
    const xiaotai_chip_cap_t *discovery = query ? query(XIAOTAI_CHIP_DISCOVERY) : NULL;
    if (!discovery || discovery->struct_size < sizeof(*discovery) ||
        discovery->id != XIAOTAI_CHIP_DISCOVERY || discovery->major != XIAOTAI_CHIP_API_VERSION_MAJOR ||
        discovery->minor < (id == XIAOTAI_CHIP_TENSOR ? 6U : 4U)) return NULL;
    const xiaotai_chip_cap_t *cap = query(id);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != id || cap->major != major ||
        cap->minor < minor || !cap->limit || (cap->features & features) != features ||
        cap->ops_size < ops_size) return NULL;
    return cap->ops ? cap : NULL;
}

/* Only the managed assembly enables these adapters. As for stream
 * getters, its selected board supplies the static query in ctx. Neither
 * camera/microphone nor display getter addresses identify a provider:
 * generated boards may wrap getters, or expose only a processor. */
static inline const xiaotai_chip_cap_t *integrated_processor(uint32_t id, uint32_t major, uint32_t minor,
                                                              uint32_t features, size_t ops_size)
{
    const xiaotai_board_ops_t *board = xiaotai_board_selected();
    return board ? integrated_cap(board->ctx, id, major, minor, features, ops_size) : NULL;
}

static inline const void *integrated_part(void *ctx, uint32_t id, uint32_t major,
                                          uint32_t minor, uint32_t features, size_t ops_size)
{
    const xiaotai_chip_cap_t *cap = integrated_cap(ctx, id, major, minor, features, ops_size);
    return cap ? cap->ops : NULL;
}

static inline bool usable_stream(const xiaotai_stream_ops_t *io, bool output)
{
    if (!io->open || !io->close) return false;
    return output ? io->submit && io->wait && io->cancel : io->acquire && io->release;
}

/* Both a failed wait and a failed cancellation retain all caller buffers.
 * Only a successful completion or cancellation lets the caller reuse them.
 * Report the first wait error even if draining later succeeds. */
static inline xiaotai_err_t integrated_complete(const xiaotai_stream_ops_t *io,
                                                 xiaotai_job_t *job, uint32_t timeout_ms)
{
    xiaotai_err_t result;
    uint32_t produced;
    xiaotai_err_t rc = io->wait(job, timeout_ms, &result, &produced);
    if (!rc) return result;
    while (io->cancel(job, UINT32_MAX) != XIAOTAI_OK) {
        if (!io->wait(job, UINT32_MAX, &result, &produced)) break;
        xiaotai_delay_ms(1);
    }
    return rc;
}
