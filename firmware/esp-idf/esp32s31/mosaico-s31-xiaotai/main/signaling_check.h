// SPDX-License-Identifier: MIT
#pragma once
/* Board check of the signaling base (signaling_check.c). */

/* Prints its steps; returns the number of failed steps. */
unsigned signaling_check(void);

/* After the desk self-test: the call module's arbitration counters. */
unsigned call_check(void);

/* After the call check: the AI chat's counters and the screen's AI lines. */
unsigned ai_chat_check(void);

/* After the AI chat check: this board's device profile as a protocol frame
 * (core/protocol) from the build's real version (which must be
 * expected_version), written and parsed back, the same as the bridge sends. */
unsigned protocol_check(const char *board, const char *revision, const char *expected_version);
