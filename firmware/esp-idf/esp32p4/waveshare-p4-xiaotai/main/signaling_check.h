// SPDX-License-Identifier: MIT
#pragma once
/* Board check of the signaling base (signaling_check.c). */

/* Prints its steps; returns the number of failed steps. */
unsigned signaling_check(void);

/* After the desk self-test: the call module's arbitration counters. */
unsigned call_check(void);

/* After the call check: the AI chat's counters and the screen's AI lines. */
unsigned ai_chat_check(void);
