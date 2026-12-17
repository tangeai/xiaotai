// SPDX-License-Identifier: MIT
#pragma once
/* Board check of the call media (media_check.c). */

/* After the call check: the real microphone through a talking loopback call
 * over PCMA 8 kHz and back, nothing played. Prints its steps; returns the
 * number of failed steps. */
unsigned media_check(void);

/* The intercom room's media on the real microphone (core/intercom over its
 * loopback link): push to talk sends PCMA 8 kHz that comes back decoded,
 * release stops it, an answered call suspends the room and talks, the hangup
 * resumes it, leaving hangs the link up; 0 dropped, 0 overruns, heap back to
 * the byte. Returns the number of failed steps. */
unsigned room_media_check(void);
