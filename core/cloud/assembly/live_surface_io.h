// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_types.h"

/* The startup owner selects providers. Only the process holds a surface
 * lease, from successful open until foreground shutdown. */
typedef struct {
    int (*open)(xiaotai_ui_surface_t *);
    xiaotai_err_t (*install)(const xiaotai_ui_surface_t *, xiaotai_live_video_generation_fn,
                             xiaotai_live_video_copy_fn);
    void (*uninstall)(void);
    void (*close)(void);
    xiaotai_live_video_generation_fn generation;
    xiaotai_live_video_copy_fn copy;
} live_surface_io_t;

xiaotai_err_t xt_live_install_surface(const live_surface_io_t *io);
