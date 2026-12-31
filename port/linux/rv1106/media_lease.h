// SPDX-License-Identifier: MIT
#pragma once

/* Internal to the integrated device. The caller serializes transitions under
 * the same lock as VI buffer loans. The encoded stream belongs to PCM, while
 * the raw detector has a separate claim on the shared hardware. */
enum xt_media_user { XT_PCM, XT_NV12 };
typedef struct {
    unsigned users;
    /* A raw acquire may return -EINPROGRESS while the OEM exits. Retry
     * under the same lock, or restore on a matching leave. A synchronous
     * PCM acquire may take over that handoff without a restart. */
    unsigned pending;
    int (*acquire)(enum xt_media_user first);
    int (*start)(enum xt_media_user user);
    void (*stop)(enum xt_media_user user);
    int (*restore)(void);
    /* Optional short handoff, only after the last successful PCM use. */
    int (*handoff_pcm)(void);
} xt_media_lease_t;
int xt_media_enter(xt_media_lease_t *lease, enum xt_media_user user);
int xt_media_leave(xt_media_lease_t *lease, enum xt_media_user user);
