// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

/* Private OpenKit input bank. Choose IRQ mode or polling, never both.
 * Registration and reads are task-only. Ticks are safe in an ISR.
 * Negative samples indicate an indeterminate input, never a release. */
typedef void (*openkit_edge_fn)(void *);
int openkit_pads_listen(openkit_edge_fn gpio20, openkit_edge_fn gpio22,
                        openkit_edge_fn wake);
uint32_t openkit_pads_tick(void);
int openkit_pads_open(void);
int openkit_wake_open(void);
int openkit_pads_read(void);
int openkit_wake_read(void);
